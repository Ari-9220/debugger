#include <elf.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_PARAMS 6 //params that are passed in registers

/*
 * Fork a child process and set it up for tracing.
 * Replaces the child's image with the target program.
 */
pid_t run_target(char* const argv[])
{
    pid_t pid = fork();
    if (pid > 0) {
        return pid;
    } else if (pid == 0) {
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) < 0) {
            perror("ptrace");
            exit(1);
        }
        execv(argv[0], argv);
        perror("failed to run the program");
        exit(1);
    } else {
        perror("fork");
        exit(1);
    }
    return 0;
}

void* get_elf_content(const char* file_name, long* size)
{
    // Open ELF file for reading
    int elf_fd = open(file_name, O_RDONLY);
    if (elf_fd < 0) {
        perror("failed to open file");
        return NULL;
    }

    // Get file size
    struct stat elf_stats;
    int ret = fstat(elf_fd, &elf_stats);
    if (ret < 0) {
        perror("fstat failed");
        close(elf_fd);
        return NULL;
    }
    long file_size = elf_stats.st_size;

    // Allocate memory for the file content
    void* file_content = malloc(file_size);
    if (!file_content) {
        perror("malloc failed");
        close(elf_fd);
        return NULL;
    }

    // Read ELF file content into memory
    ret = read(elf_fd, file_content, file_size);
    if (ret < file_size) {
        perror("read failed or incomplete");
        free(file_content);
        close(elf_fd);
        return NULL;
    }
    close(elf_fd);

    *size = file_size;
    return file_content;
}

//checks that the file is a 64-bit x86 executable with a fixed address
bool is_supported_elf(const void* file_contents, long file_size)
{
    const Elf64_Ehdr *ehdr = file_contents;
    if (file_size < (long)sizeof(*ehdr) || memcmp(ehdr->e_ident, ELFMAG, SELFMAG) != 0
        || ehdr->e_ident[EI_CLASS] != ELFCLASS64 || ehdr->e_machine != EM_X86_64
        || ehdr->e_shoff > (unsigned long)file_size
        || ehdr->e_shnum * sizeof(Elf64_Shdr) > file_size - ehdr->e_shoff) {
        fprintf(stderr, "PRF:: not an x86-64 ELF file\n");
        return false;
    }
    if (ehdr->e_type != ET_EXEC) {
        fprintf(stderr, "PRF:: only fixed-address executables are supported, compile with gcc -no-pie\n");
        return false;
    }
    return true;
}

//returns the virtual address of target_sym, or 0 if it was not found
unsigned long parse_elf(const char* target_sym, void* file_contents)
{
    Elf64_Ehdr *ehdr = (Elf64_Ehdr *)file_contents; //read ELF header

    //locate section headers
    Elf64_Shdr *shdr_table = (Elf64_Shdr *)(file_contents+ehdr->e_shoff);//file_contents+ehdr->e_shoff points to start of section header table
    int shnum = ehdr->e_shnum; //amount of section headers in the file

    Elf64_Shdr *symtab_shdr = NULL;
    Elf64_Shdr *strtab_shdr = NULL;

    for (int i = 0; i < shnum; i++){
        if (shdr_table[i].sh_type == SHT_SYMTAB){//found symbol table
            symtab_shdr = &shdr_table[i];//sym table section header
            strtab_shdr = &shdr_table[symtab_shdr->sh_link]; //symtab_shdr->sh_link is the number of the string table
            break;
        }
    }

    if (!symtab_shdr || !strtab_shdr){//missing symbol table or matching str table
        return 0;
    }

    Elf64_Sym *syms = (Elf64_Sym *)(file_contents + symtab_shdr->sh_offset);//symbol table
    int num_syms = symtab_shdr -> sh_size / symtab_shdr->sh_entsize; //size / entry_size gives the number of symbols
    char *strtab = (char *)(file_contents + strtab_shdr->sh_offset); //pointer to strtab

    for (int i = 0; i < num_syms; i++) {
        char* sym_name = strtab + syms[i].st_name; //st_name is an index into the string table
        if (strcmp(sym_name, target_sym) == 0){//found the required function symbol
            return syms[i].st_value; //in executable files, st_value is the address
        }
    }
    return 0;//return 0 if target sym wasn't found
}

void print_params(struct user_regs_struct regs, int nr_params){
    int reg_array[MAX_PARAMS] = {(int)regs.rdi, (int)regs.rsi, (int)regs.rdx, (int)regs.rcx, (int)regs.r8, (int)regs.r9};//array of all potential parameters by order
    if (nr_params > 0){
        printf("%d", reg_array[0]);
    }
    for (int i = 1; i < nr_params; i++){
        printf(", %d", reg_array[i]);
    }
}

//true if the child is gone, prints a message if a signal killed it
static bool child_finished(int wait_status)
{
    if (WIFSIGNALED(wait_status)) {
        printf("PRF:: the program was killed by signal %d\n", WTERMSIG(wait_status));
    }
    return WIFEXITED(wait_status) || WIFSIGNALED(wait_status);
}

//a signal that arrived during a single step, waiting to be passed to the child
static int pending_signal = 0;

//lets the child run until it hits a breakpoint, passing on any other signal. Returns false if the child is gone
static bool run_to_breakpoint(pid_t child_pid)
{
    int wait_status;
    while (true) {
        ptrace(PTRACE_CONT, child_pid, NULL, (void*)(long)pending_signal);
        pending_signal = 0;
        wait(&wait_status);
        if (child_finished(wait_status)) {
            return false;
        }
        if (WSTOPSIG(wait_status) == SIGTRAP) {
            return true;
        }
        pending_signal = WSTOPSIG(wait_status);
    }
}

//runs one instruction. Returns false if the child is gone
static bool single_step(pid_t child_pid)
{
    int wait_status;
    int deliver_now = 0;
    while (true) {
        ptrace(PTRACE_SINGLESTEP, child_pid, NULL, (void*)(long)deliver_now);
        deliver_now = 0;
        wait(&wait_status);
        if (child_finished(wait_status)) {
            return false;
        }
        int sig = WSTOPSIG(wait_status);
        if (sig == SIGTRAP) {
            return true;
        }
        if (sig == SIGSEGV || sig == SIGBUS || sig == SIGFPE || sig == SIGILL) {
            deliver_now = sig; //caused by the instruction itself
        } else {
            pending_signal = sig; //first finish the step
        }
    }
}

/*
 * Main debugger tracing loop.
 */
void run_tracer(pid_t child_pid, unsigned long addr, int nr_params)
{
    int wait_status;
    struct user_regs_struct regs;
    wait(&wait_status);//first wait - returns just before child starts running
    if (child_finished(wait_status)) {
        return;
    }

    long first_inst_word = ptrace(PTRACE_PEEKTEXT, child_pid, addr, NULL);
    first_inst_word &= 0xFF; //mask only the first byte
    if (first_inst_word == 0x55){//0x55 is push %rbp
        printf("PRF:: This function starts by pushing rbp\n");
    }

    //tracing loop
    long original_data_func = ptrace(PTRACE_PEEKTEXT, child_pid, (void*)addr, NULL);//save original data
    unsigned long data_trap = (original_data_func & 0xFFFFFFFFFFFFFF00) | 0xCC;
    long original_data_ret = 0;
    unsigned long return_addr = 0;
    int call_counter = 1;
    int depth = 0;
    long target_rsp = 0; //holds the rsp value of the outermost recursive call for comparing later

    while(true){
        ptrace(PTRACE_POKETEXT, child_pid, (void*)addr, (void*)data_trap);
        if (!run_to_breakpoint(child_pid)){//the child is gone (never reached the func again)
            return;
        }

        ptrace(PTRACE_GETREGS, child_pid, NULL, &regs);//read regs
        regs.rip -= 1;//rip-- to run the original instruction
        ptrace(PTRACE_POKETEXT, child_pid, (void*)addr, (void*)original_data_func);//return original instruction
        ptrace(PTRACE_SETREGS, child_pid, NULL, &regs);

        if (regs.rip == return_addr){//finished call chain, back to depth 0
            ptrace(PTRACE_POKETEXT, child_pid, (void*)return_addr, (void*)original_data_ret);//restore original instruction

            if ((long)regs.rsp == target_rsp){//currently looking at the outer most recursive call
                depth = 0;
                printf("PRF::   call to function returned with %d\n", (int)regs.rax);
                continue;//no need to single step here because we're not re-adding the breakpoint
            }

            //reached the break point at return address but from a different recursive call
            unsigned long data_trap_ret = (original_data_ret & 0xFFFFFFFFFFFFFF00) | 0xCC;
            if (!single_step(child_pid)) { return; }
            ptrace(PTRACE_POKETEXT, child_pid, (void*)return_addr, (void*)data_trap_ret); //re-add breakpoint at return address
            continue;
        }

        if (depth == 0){//not a recursive call
            return_addr = ptrace(PTRACE_PEEKTEXT, child_pid, (void *)regs.rsp, NULL); //rsp points to the return addr on stack
            original_data_ret = ptrace(PTRACE_PEEKTEXT, child_pid, (void*)return_addr, NULL);//original instruction
            unsigned long data_trap_ret = (original_data_ret & 0xFFFFFFFFFFFFFF00) | 0xCC;
            ptrace(PTRACE_POKETEXT, child_pid, (void*)return_addr, (void*)data_trap_ret); //breakpoint at return address
            printf("PRF:: run #%d called with (", call_counter);
            print_params(regs, nr_params);
            printf("):\n");
            call_counter++;
            depth++;
            target_rsp = regs.rsp + 8;//rsp value of the calling function. +8 to counteract pushing return address during call
            if (!single_step(child_pid)) { return; }
            continue;
        }

        //recursive call
        printf("PRF::     entered recursive call with (");
        print_params(regs, nr_params);
        printf(")\n");
        depth++;
        if (!single_step(child_pid)) { return; }
    }

}

int main(int argc, char* const argv[])
{
    if (argc < 4) {
        printf("usage: <sym_name> <number of input params> <elf_path> "
               "[optional input params for elf file]\n");
        return 0;
    }

    const char* sym_name  = argv[1];
    int nr_params         = strtol(argv[2], NULL, 10);
    const char* file_name = argv[3];

    if (nr_params < 0 || nr_params > MAX_PARAMS) {
        fprintf(stderr, "PRF:: number of params must be between 0 and %d\n", MAX_PARAMS);
        return 1;
    }
    setvbuf(stdout, NULL, _IOLBF, 0); //keep our output in order with the output of the traced program

    // Put file content into memory for parsing
    long file_size = 0;
    void* file_content = get_elf_content(file_name, &file_size);
    if (!file_content) {
        return 1;
    }
    if (!is_supported_elf(file_content, file_size)) {
        free(file_content);
        return 1;
    }

    // Find the symbol address
    unsigned long addr = parse_elf(sym_name, file_content);
    // Free the allocated memory
    free(file_content);

    //test if found a valid address and print it
    if (addr == 0){
        printf("PRF:: symbol not found\n");
        return 1;
    }
    printf("PRF:: symbol address is 0x%lX\n", addr);

    // Launch the target program
    pid_t child_pid = run_target(argv + 3);

    // Run the tracer
    run_tracer(child_pid, addr, nr_params);

    return 0;
}
