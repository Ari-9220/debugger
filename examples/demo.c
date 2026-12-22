#include <stdio.h>

int add(int a, int b)
{
    return a + b;
}

int factorial(int n)
{
    return n <= 1 ? 1 : n * factorial(n - 1);
}

int main(void)
{
    int sum = add(2, 3) + add(-4, 1);
    return factorial(4) + sum == 26 ? 0 : 1;
}
