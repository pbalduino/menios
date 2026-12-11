# TinyCrypt

The kernel uses the HMAC_DRBG, HMAC, SHA-256 and utility modules from Intel's
TinyCrypt. The C sources and headers come from commit
`cf24c907a61c01bc2c4e1ee0ae24457c27a840a2`. The local HMAC change initializes the dummy input used by the short-key timing
padding path, so it never reads uninitialized stack bytes. The upstream repository is
archived. Changes to these primitives require local review. The original
license accompanies the sources.

[Upstream revision](https://github.com/intel/tinycrypt/tree/cf24c907a61c01bc2c4e1ee0ae24457c27a840a2) ·
[License](LICENSE)
