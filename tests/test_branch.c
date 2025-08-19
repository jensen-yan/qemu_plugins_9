/*
 * Test program to verify branch tracing functionality
 * Contains various types of branches for RISC-V
 */
#include <stdio.h>

int fibonacci(int n) {
    if (n <= 1) {        // conditional branch
        return n;
    }
    return fibonacci(n-1) + fibonacci(n-2);  // function calls
}

int test_simple_loops(void) {
    int i;
    int sum = 0;
    // Simple for loop with conditional branch
    for (i = 0; i < 5; i++) {
        sum += i;
    }
    return sum;
}

void test_loops(void) {
    int i;
    
    // Simple for loop with conditional branch
    for (i = 0; i < 5; i++) {
        printf("Loop iteration: %d\n", i);
    }
    
    // While loop with conditional branch
    i = 0;
    while (i < 3) {
        printf("While iteration: %d\n", i);
        i++;
    }
    
    // Switch statement (generates jump table)
    for (i = 0; i < 4; i++) {
        switch (i) {
            case 0:
                printf("Case 0\n");
                break;
            case 1:
                printf("Case 1\n");
                break;
            case 2:
                printf("Case 2\n");
                break;
            default:
                printf("Default case\n");
                break;
        }
    }
}

int main(void) {
    // printf("Branch trace test program\n");
    
    // Unconditional branch (function call)
    test_simple_loops();

    // test_loops();
    
    // // Recursive function calls
    // int result = fibonacci(5);
    // printf("Fibonacci(5) = %d\n", result);
    
    // // Conditional branches
    // if (result > 5) {
    //     printf("Result is greater than 5\n");
    // } else {
    //     printf("Result is not greater than 5\n");
    // }
    
    // // More conditional branches
    // for (int i = 0; i < 3; i++) {
    //     if (i % 2 == 0) {
    //         printf("Even: %d\n", i);
    //     } else {
    //         printf("Odd: %d\n", i);
    //     }
    // }
    
    // printf("Test completed\n");
    return 0;  // return statement
}