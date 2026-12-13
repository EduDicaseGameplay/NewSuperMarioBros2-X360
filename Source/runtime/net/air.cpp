#include "air.h"

namespace net {

bool air_start() { return false; }
void air_send(const void *, size_t) {}
bool air_recv(std::vector<uint8_t> &) { return false; }

}  // namespace net
