#include "Simlator.hpp"

void cpu_exec(uint64_t n) {
    auto *sim = Simlator::try_instance();
    switch(sim->get_state()) {
        case END: case ABORT: case QUIT:
        printf("Program execution has ended. To restart the program, exit NEMU and run again.\n");
        return;
        default: sim->set_state(RUNNING); break;
    }

    sim->execute(n);
}
