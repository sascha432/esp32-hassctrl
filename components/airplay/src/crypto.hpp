#pragma once

// RAOP's cryptography through PSA (mbedTLS 4): the RSA key every AirPlay 1 receiver has (the
// AirPort Express's, published long ago; the senders check that the receiver holds it), the
// answer to the sender's Apple-Challenge, the AES key of ANNOUNCE it unwraps, and the audio
// packets' AES-128-CBC.

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "psa/crypto.h"

namespace hc::airplay::detail {

class Rsa {
public:
    ~Rsa();
    // the key, twice (PSA gives a key one algorithm): false when PSA does not take it
    bool open();
    void close();
    // Apple-Challenge (base64, 16 bytes) with the receiver's address on that connection (IPv4: 4
    // bytes, IPv6: 16) and its MAC: Apple-Response, base64 without padding, into `out`
    bool answer(std::string_view challenge, const uint8_t *address, size_t address_size, const uint8_t (&mac)[6],
                char *out, size_t out_size);
    // rsaaeskey of ANNOUNCE (base64, RSA-OAEP with SHA-1): the session's AES key
    bool unwrap(std::string_view key, uint8_t (&out)[16]);

private:
    psa_key_id_t sign_ = PSA_KEY_ID_NULL;
    psa_key_id_t decrypt_ = PSA_KEY_ID_NULL;
};

// The audio packets' AES-128-CBC: each packet from the session's IV again, the whole blocks
// encrypted, the rest of it as it is.
class PacketCipher {
public:
    ~PacketCipher();
    bool open(const uint8_t (&key)[16], const uint8_t (&iv)[16]);
    void close();
    bool is_open() const
    {
        return key_ != PSA_KEY_ID_NULL;
    }
    // `size` bytes of `in` into `out` (another buffer of at least `size`)
    bool decrypt(const uint8_t *in, size_t size, uint8_t *out);

private:
    psa_key_id_t key_ = PSA_KEY_ID_NULL;
    uint8_t iv_[16] = {};
};

} // namespace hc::airplay::detail
