namespace cl
{
    void run_interpreter();
}

static void local() { cl::run_interpreter(); }

void dispatch(int) { local(); }
void dispatch(double) {}
