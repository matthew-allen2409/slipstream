#include "md_client.hpp"
#include "replay_client.hpp"

int main(int argc, char** argv) {
    return slipstream::replay::run_replay_client<slipstream::replay::MdClient>(argc, argv);
}
