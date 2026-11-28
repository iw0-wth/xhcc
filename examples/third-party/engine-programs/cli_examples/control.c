int increment(int x) {
    return x + 1;
}

int entry(void) {
    int i = 0;
    int answer = 39;
    while (i < 3) {
        answer = increment(answer);
        i = i + 1;
    }
    if (answer == 42) {
        return answer;
    } else {
        return 0;
    }
}
