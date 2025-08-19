
int test_simple_loops(void) {
    int i;
    int sum = 0;
    // Simple for loop with conditional branch
    for (i = 0; i < 5; i++) {
        sum += i;
    }
    return sum;
}


int main(void) {
    test_simple_loops();
    return 0;  // return statement
}