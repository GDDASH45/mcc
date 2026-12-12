static int sum(int a, int b)
{
    return a + b;
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc < 1)
        return 1;
    return sum(2, 3) == 5 ? 0 : 1;
}
