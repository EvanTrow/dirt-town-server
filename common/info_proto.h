// Info query protocol between the server browser and dtserver's info port.
//
// Request:  "DTQ1" + 4-byte nonce, zero-padded to kRequestSize bytes. The padding keeps the
//           response from being much larger than the request, so the port is a poor amplifier.
// Response: "DTR1" + the same nonce + UTF-8 JSON, at most kMaxResponse bytes.
#pragma once
#include <cstddef>
#include <cstdint>

namespace dt::info {

constexpr char kRequestMagic[4] = {'D', 'T', 'Q', '1'};
constexpr char kResponseMagic[4] = {'D', 'T', 'R', '1'};
constexpr std::size_t kRequestSize = 256;
constexpr std::size_t kMaxResponse = 1000;

}  // namespace dt::info
