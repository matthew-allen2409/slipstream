// Order entry client: replays Trade rows on the file's schedule.
// TODO(M1 #12): send them to slipstream and print the NewOrder / Heartbeat / SessionControl
// messages it sends back.
#include "codec/messages.hpp"
#include "replay_client.hpp"

int main(int argc, char** argv) {
    return slipstream::replay::run_replay_client<slipstream::codec::Trade>("oe_client", argc, argv);
}
