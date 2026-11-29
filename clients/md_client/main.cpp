// Market data client: replays Quote rows on the file's schedule.
// TODO(M1 #11): send them to slipstream as GCMD/1 frames instead of printing.
#include "codec/messages.hpp"
#include "replay_client.hpp"

int main(int argc, char** argv) {
    return slipstream::replay::run_replay_client<slipstream::codec::Quote>("md_client", argc, argv);
}
