#include "oe_client.hpp"
#include "replay_client.hpp"

int main(int argc, char** argv) {
    return slipstream::replay::run_replay_client<slipstream::replay::OeClient>(argc, argv);
}
