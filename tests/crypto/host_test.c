// SPDX-License-Identifier: BSD-2-Clause
//
// libsec 宿主机自测：SM3/SM4/SM4-GCM/HMAC-SM3/HKDF-SM3 标准向量、
// 记录层篡改/重放/截断测试、PSK 握手（socketpair + fork）正反例。
//
// 编译与运行见 tests/crypto/run_host_tests.sh。
#include "user/libsec/sec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>

static int checks_run;
static int checks_fail;

static int
hexval(int c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

static int
hex2bin(const char *hex, uchar *out, int max)
{
  int n = 0;

  if (hex[0] == '-')
    return 0;
  while (hex[0] && hex[1]) {
    int hi = hexval(hex[0]), lo = hexval(hex[1]);
    if (hi < 0 || lo < 0 || n >= max)
      return -1;
    out[n++] = (uchar)((hi << 4) | lo);
    hex += 2;
  }
  return n;
}

static void
check_hex(const char *name, const uchar *got, int gotlen, const char *exphex)
{
  uchar exp[512];
  int explen;

  checks_run++;
  explen = hex2bin(exphex, exp, sizeof(exp));
  if (explen < 0 || explen != gotlen || memcmp(got, exp, (size_t)gotlen) != 0) {
    int i;
    printf("FAIL %s\n  got: ", name);
    for (i = 0; i < gotlen; i++)
      printf("%02x", got[i]);
    printf("\n  exp: %s\n", exphex);
    checks_fail++;
  } else {
    printf("ok   %s\n", name);
  }
}

static void
check_int(const char *name, int cond)
{
  checks_run++;
  if (cond)
    printf("ok   %s\n", name);
  else {
    printf("FAIL %s\n", name);
    checks_fail++;
  }
}

static void
test_sm3(void)
{
  struct sm3_ctx c;
  uchar out[32], out2[32];
  char big[65];
  uchar data[64];
  int i;

  sm3_hash((const uchar *)"", 0, out);
  check_hex("SM3(\"\")", out, 32,
            "1ab21d8355cfa17f8e61194831e81a8f22bec8c728fefb747ed035eb5082aa2b");
  sm3_hash((const uchar *)"abc", 3, out);
  check_hex("SM3(\"abc\")", out, 32,
            "66c7f0f462eeedd9d1f2d46bdc10e4e24167c4875cf2f7a2297da02b8f4ba8e0");
  sm3_hash((const uchar *)"abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd",
           64, out);
  check_hex("SM3(\"abcd\"*16)", out, 32,
            "debe9ff92275b8a138604889c18e5a4d6fdb70e5387e5765293dcba39c0c5732");
  memset(big, 'a', 64);
  for (i = 0; i < 64; i++)
    data[i] = (uchar)big[i];
  sm3_hash(data, 64, out);
  check_hex("SM3(\"a\"*64)", out, 32,
            "616ec433c359e7c2b19f360e2b8f2a1b6e9ed76b8dc1a7d207b31a5341c611e9");

  // 逐字节流式更新与一次性哈希一致
  sm3_init(&c);
  for (i = 0; i < 64; i++)
    sm3_update(&c, &data[i], 1);
  sm3_final(&c, out2);
  check_int("SM3 streaming == one-shot", memcmp(out, out2, 32) == 0);
}

static void
test_hmac_hkdf(void)
{
  uchar out[32], one[32], prk[32], okm[42];
  uchar longkey[80], msg2[25];
  struct hmac_sm3_ctx hc;
  int i;

  hmac_sm3((const uchar *)"key", 3,
           (const uchar *)"The quick brown fox jumps over the lazy dog", 43, out);
  check_hex("HMAC-SM3(key, fox)", out, 32,
            "bd4a34077888162b210645b8ebf74b9af357303789357a27c7fc457244ebd398");
  memcpy(one, out, 32);

  for (i = 0; i < 80; i++)
    longkey[i] = (uchar)i;
  memcpy(msg2, "test message for hmac sm3", 25);
  hmac_sm3(longkey, 80, msg2, 25, out);
  check_hex("HMAC-SM3(long key)", out, 32,
            "7e8c809922fdbb7c45018856965de42e9e946dcb7a5c8f18910de2bd5e290895");

  hmac_sm3_init(&hc, (const uchar *)"key", 3);
  hmac_sm3_update(&hc, (const uchar *)"The quick brown", 15);
  hmac_sm3_update(&hc, (const uchar *)" fox jumps over the lazy dog", 28);
  hmac_sm3_final(&hc, prk);
  check_int("HMAC-SM3 streaming == one-shot", memcmp(prk, one, 32) == 0);

  {
    uchar ikm[22], salt[13], info[10];
    for (i = 0; i < 22; i++)
      ikm[i] = 0x0b;
    for (i = 0; i < 13; i++)
      salt[i] = (uchar)i;
    for (i = 0; i < 10; i++)
      info[i] = (uchar)(0xf0 + i);
    hkdf_sm3_extract(salt, 13, ikm, 22, prk);
    check_hex("HKDF-SM3 extract", prk, 32,
              "e0d6f7b0bd056327b7659f1f39ad850561fbcf4fb10fb58e88eafa55cf7cd01e");
    hkdf_sm3_expand(prk, 32, info, 10, okm, 42);
    check_hex("HKDF-SM3 expand", okm, 42,
              "c69fe91b7aaee2dd5718d72dcaee0cce93f1b8e41f792da51261b6a517e68b36ed2c595572b01dfa359b");
  }
}

static void
test_sm4(void)
{
  static const char *keyhex = "0123456789abcdeffedcba9876543210";
  uchar key[16], pt[16], ct[16], back[16], block[16], next[16];
  struct sm4_ctx enc, dec;
  int i;

  hex2bin(keyhex, key, 16);
  hex2bin(keyhex, pt, 16);
  sm4_setkey_enc(&enc, key);
  sm4_encrypt_block(&enc, pt, ct);
  check_hex("SM4 block vector", ct, 16,
            "681edf34d206965e86b3e94f536e4246");

  sm4_setkey_dec(&dec, key);
  sm4_decrypt_block(&dec, ct, back);
  check_int("SM4 decrypt roundtrip", memcmp(back, pt, 16) == 0);

  memcpy(block, pt, 16);
  for (i = 0; i < 1000000; i++) {
    sm4_encrypt_block(&enc, block, next);
    memcpy(block, next, 16);
  }
  check_hex("SM4 1,000,000 iterations", block, 16,
            "595298c7c6fd271f0402f804c33d3f66");
}

static void
test_sm2(void)
{
  uchar priv[32], pub[65], sig[64], rnd[32], msg[14];
  uchar seed[32], kpriv[32], kpub[65], pub2[65];
  uchar privc[32], privs[32], pubc[65], pubs[65], sh1[32], sh2[32];
  uchar emsg[27], ct[200], back[64];
  uint outlen = 0, mlen = 0;
  int i;

  memcpy(msg, "message digest", 14);
  hex2bin("3945208F7B2144B13F36E38AC6D39F95889393692860B51A42FB81EF4DF7C5B8",
          priv, 32);
  check_int("SM2 pub_from_priv (GM/T vector)",
            sm2_pub_from_priv(priv, pub) == 0);
  check_hex("SM2 pub", pub, 65,
            "04"
            "09f9df311e5421a150dd7d161e4bc5c672179fad1833fc076bb08ff356f35020"
            "ccea490ce26775a52dc6ea718cc1aa600aed05fbf35e084a6632f6072da9ad13");

  for (i = 0; i < 32; i++)
    seed[i] = (uchar)i;
  check_int("SM2 keygen_from_seed", sm2_keygen_from_seed(seed, kpriv, kpub) == 0);
  check_hex("SM2 keygen priv", kpriv, 32,
            "8b30adf90c16b9e3c1a777b7d4009a41f6aab319bb829ec745d92c5addf1fd76");
  check_hex("SM2 keygen pub", kpub, 65,
            "04"
            "4b7892ce5794d27cd1152cf861c69ec09538168cc9ccfd9bf4e49416d2311b13"
            "4273f4aac175bda811d0b6a414b2b5f77cbe5fbe50f6ccefa509079fdaeabfd5");

  for (i = 0; i < 32; i++)
    rnd[i] = (uchar)i;
  check_int("SM2 sign (deterministic rand)",
            sm2_sign(priv, msg, 14, rnd, sig) == 0);
  check_hex("SM2 signature", sig, 64,
            "d09e3996ce7f03952f4b06434619815e4b12a155ece41eebf3755e734a292a00"
            "3ac2ae8b914be5a254907dfe2eff354cc66147a366a55922bcc40dfe24fb315d");
  check_int("SM2 verify own", sm2_verify(pub, msg, 14, sig) == 0);
  check_int("SM2 rejects tampered message",
            sm2_verify(pub, (const uchar *)"message digesT", 14, sig) != 0);
  sig[0] ^= 0x01;
  check_int("SM2 rejects tampered signature", sm2_verify(pub, msg, 14, sig) != 0);
  sig[0] ^= 0x01;
  sm2_pub_from_priv(kpriv, pub2);
  check_int("SM2 rejects wrong public key", sm2_verify(pub2, msg, 14, sig) != 0);
  pub[64] ^= 0x01;
  check_int("SM2 rejects invalid public point",
            sm2_verify(pub, msg, 14, sig) != 0);
  pub[64] ^= 0x01;

  hex2bin("1111111111111111111111111111111111111111111111111111111111111111",
          privc, 32);
  hex2bin("2222222222222222222222222222222222222222222222222222222222222222",
          privs, 32);
  check_int("SM2 pub_c", sm2_pub_from_priv(privc, pubc) == 0);
  check_int("SM2 pub_s", sm2_pub_from_priv(privs, pubs) == 0);
  check_hex("SM2 ECDH pub_c", pubc, 65,
            "04"
            "852611f744af045689dcfbf4c0437730d2d2de332ab7f0fc02769c5fab8a8943"
            "7d9384f19ab882ed668a28936db92475aa79aef8690ee36f6fb77c69b9b571f8");
  check_hex("SM2 ECDH pub_s", pubs, 65,
            "04"
            "4467e6043f38645e740050f3d6c9d6a0bf6b13d3b57892842be9b75cca3ce88"
            "4f0b5c27a16795142fa467fe6818cdb393c95f8e17d28f7e0a6557bbea8d65034");
  check_int("SM2 ECDH both sides",
            sm2_ecdh(privc, pubs, sh1) == 0 &&
            sm2_ecdh(privs, pubc, sh2) == 0);
  check_hex("SM2 ECDH shared", sh1, 32,
            "50c3e8e30646e0b9d10d329afce30ec522c51a72ed1641d896da4319d9fbbb59");
  check_int("SM2 ECDH agreed", memcmp(sh1, sh2, 32) == 0);

  memcpy(emsg, "SM2 encryption test message", 27);
  check_int("SM2 encrypt",
            sm2_encrypt(pub, emsg, 27, rnd, ct, sizeof(ct), &outlen) == 0 &&
            outlen == 124);
  check_hex("SM2 encryption vector", ct, outlen,
            "04f3ce63d073c77dcee477d40ac3c2a89f09174c81e434f125155df4023339def7"
            "907a46471d2d3d39b6e8988b81b0839321d65d46d981e93dd440550253ecccf0"
            "c4b07f05741cd3fd3cfbaa4070e135211ff67246294fe8ebcf88be852fb61ce0"
            "6ef74761683c1d6be940b9bfb32d05719e2f6bc8b1314768fe2038");
  check_int("SM2 decrypt",
            sm2_decrypt(priv, ct, outlen, back, sizeof(back), &mlen) == 0 &&
            mlen == 27 && memcmp(back, emsg, 27) == 0);
  ct[outlen - 1] ^= 0x01;
  check_int("SM2 decrypt rejects tampered C2",
            sm2_decrypt(priv, ct, outlen, back, sizeof(back), &mlen) != 0);
  ct[outlen - 1] ^= 0x01;
  ct[66] ^= 0x01;
  check_int("SM2 decrypt rejects tampered C3",
            sm2_decrypt(priv, ct, outlen, back, sizeof(back), &mlen) != 0);
  ct[66] ^= 0x01;
  check_int("SM2 decrypt rejects wrong priv",
            sm2_decrypt(kpriv, ct, outlen, back, sizeof(back), &mlen) != 0);
}

static void
test_sha256(void)
{
  uchar out[32], prk[32], okm[42];
  uchar key[20], salt[13], ikm[22], info[10];
  struct sha256_ctx sc;
  int i;

  sha256_hash((const uchar *)"abc", 3, out);
  check_hex("SHA-256(\"abc\")", out, 32,
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  sha256_hash((const uchar *)"", 0, out);
  check_hex("SHA-256(\"\")", out, 32,
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  sha256_init(&sc);
  sha256_update(&sc, (const uchar *)"ab", 2);
  sha256_update(&sc, (const uchar *)"c", 1);
  sha256_final(&sc, prk);
  check_hex("SHA-256 streaming", prk, 32,
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  for (i = 0; i < 20; i++)
    key[i] = 0x0b;
  hmac_sha256(key, 20, (const uchar *)"Hi There", 8, out);
  check_hex("HMAC-SHA256 RFC4231#1", out, 32,
            "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");
  hmac_sha256((const uchar *)"Jefe", 4,
              (const uchar *)"what do ya want for nothing?", 28, out);
  check_hex("HMAC-SHA256 RFC4231#2", out, 32,
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

  for (i = 0; i < 22; i++)
    ikm[i] = 0x0b;
  for (i = 0; i < 13; i++)
    salt[i] = (uchar)i;
  for (i = 0; i < 10; i++)
    info[i] = (uchar)(0xf0 + i);
  hkdf_sha256_extract(salt, 13, ikm, 22, prk);
  check_hex("HKDF-SHA256 extract", prk, 32,
            "077709362c2e32df0ddc3f0dc47bba6390b6c73bb50f9c3122ec844ad7c2b3e5");
  hkdf_sha256_expand(prk, 32, info, 10, okm, 42);
  check_hex("HKDF-SHA256 expand", okm, 42,
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf"
            "34007208d5b887185865");
}

static void
test_sm2_kex(void)
{
  uchar dA[32], dB[32], rA[32], rB[32];
  uchar pubA[65], pubB[65], RA[65], RB[65], RBout[65];
  uchar keyA[16], keyB[16], SA[32], SB[32], SAexp[32], SBin[32];
  const uchar *id = (const uchar *)"1234567812345678";

  memset(dA, 0x11, 32);
  memset(dB, 0x22, 32);
  memset(rA, 0x33, 32);
  memset(rB, 0x44, 32);
  check_int("SM2 KEX pubA", sm2_pub_from_priv(dA, pubA) == 0);
  check_int("SM2 KEX pubB", sm2_pub_from_priv(dB, pubB) == 0);
  check_int("SM2 KEX RA", sm2_kex_pub(rA, RA) == 0);
  check_hex("SM2 KEX RA vector", RA, 65,
            "0440fe1d2084a7eb18c6270952e3e642be6e9c74a74c41bcb1dd329179216d26c"
            "8625b564161194d76e5a4c1e5609a0823b0cbef3af32277cba9d22e7403af1e04");
  check_int("SM2 KEX RB", sm2_kex_pub(rB, RB) == 0);
  check_hex("SM2 KEX RB vector", RB, 65,
            "040bb874f3078d318da86661266a6ff9d10e44912fa8f4726255ca42547e530599"
            "430eef03b737887576ecf8b53072b66eb15c8ccb307d192a44fd1e67d40329fe");

  // B 侧先计算 RB/SB/key，并给出期望的 SA
  check_int("SM2 KEX B",
            sm2_kex_B(dB, rB, pubA, RA, id, 16, id, 16, keyB, 16,
                      RBout, SB, SAexp) == 0);
  check_hex("SM2 KEX B RB", RBout, 65, "040bb874f3078d318da86661266a6ff9d10e44912fa8f4726255ca42547e530599"
            "430eef03b737887576ecf8b53072b66eb15c8ccb307d192a44fd1e67d40329fe");
  check_hex("SM2 KEX B key", keyB, 16, "4352f10c30d58b2033e87f71a887bdfb");
  check_hex("SM2 KEX SB", SB, 32,
            "58dba68ee626ab593d399638015ef7befe1284a16e36b1faa6f9b145b4a6f061");
  check_hex("SM2 KEX SA_expect", SAexp, 32,
            "382d204296d4571520929056831ed56d46f939c6009cee1b9bef5804171e5346");

  // A 侧验证 SB，计算 key 与 SA
  memcpy(SBin, SB, 32);
  check_int("SM2 KEX A",
            sm2_kex_A(dA, rA, pubB, RB, SBin, id, 16, id, 16, keyA, 16,
                      SA) == 0);
  check_hex("SM2 KEX A key", keyA, 16, "4352f10c30d58b2033e87f71a887bdfb");
  check_hex("SM2 KEX SA", SA, 32,
            "382d204296d4571520929056831ed56d46f939c6009cee1b9bef5804171e5346");
  check_int("SM2 KEX keys agree", memcmp(keyA, keyB, 16) == 0);
  SBin[0] ^= 1;
  check_int("SM2 KEX rejects bad SB",
            sm2_kex_A(dA, rA, pubB, RB, SBin, id, 16, id, 16, keyA, 16,
                      SA) != 0);
}

static void
test_intl_aead(void)
{
  uchar key[32], nonce[12], aad[64], pt[128], ct[128], tag[16], back[128];
  uchar expct[128];
  int alen, plen, n, i;

  // AES-128 单块向量
  {
    struct aes128_ctx c;
    uchar k16[16], in[16], out[16];
    hex2bin("000102030405060708090a0b0c0d0e0f", k16, 16);
    hex2bin("00112233445566778899aabbccddeeff", in, 16);
    aes128_setkey_enc(&c, k16);
    aes128_encrypt_block(&c, in, out);
    check_hex("AES-128 block vector", out, 16,
              "69c4e0d86a7b0430d8cdb78070b4c55a");
  }
  // AES-GCM 全零用例
  memset(key, 0, 16);
  memset(nonce, 0, 12);
  aes128_gcm_encrypt(key, nonce, 0, 0, 0, 0, ct, tag);
  check_hex("AES-GCM empty tag", tag, 16, "58e2fccefa7e3061367f1d57a4e7455a");
  {
    uchar z[16] = { 0 };
    aes128_gcm_encrypt(key, nonce, 0, 0, z, 16, ct, tag);
    check_hex("AES-GCM zero ct", ct, 16,
              "0388dace60b6a392f328c2b971b2fe78");
    check_hex("AES-GCM zero tag", tag, 16,
              "ab6e47d42cec13bdf53a67b21257bddf");
  }
  // AES-GCM 带 AAD/多块向量（cryptography AESGCM 生成）
  hex2bin("000102030405060708090a0b0c0d0e0f", key, 16);
  hex2bin("0f0e0d0c0b0a090807060504", nonce, 12);
  alen = hex2bin("616263", aad, 64);
  for (i = 0; i < 60; i++)
    pt[i] = (uchar)((i * 7 + 1) & 0xff);
  check_int("AES-128-GCM encrypt",
            aes128_gcm_encrypt(key, nonce, aad, (uint)alen, pt, 60, ct,
                               tag) == 0);
  check_hex("AES-128-GCM ciphertext", ct, 60,
            "236cda48d11a17515c6781f65451911e6dd43ee9cdd5a761fa0ea3d212b14346"
            "b4799233a00124a3252e65c3b12140c1c05fd024dd3562fa53b21e75");
  check_hex("AES-128-GCM tag", tag, 16, "ae90e03b9f8f5a425cc61a72830e9a58");
  check_int("AES-128-GCM decrypt",
            aes128_gcm_decrypt(key, nonce, aad, (uint)alen, ct, 60, tag,
                               back) == 0 &&
            memcmp(back, pt, 60) == 0);
  tag[0] ^= 1;
  check_int("AES-128-GCM rejects wrong tag",
            aes128_gcm_decrypt(key, nonce, aad, (uint)alen, ct, 60, tag,
                               back) != 0);

  // ChaCha20-Poly1305 RFC 8439 §2.8.2
  {
    const char *phex =
      "4c616469657320616e642047656e746c656d656e206f662074686520636c61737320"
      "6f66202739393a204966204920636f756c64206f6666657220796f75206f6e6c7920"
      "6f6e652074697020666f7220746865206675747572652c2073756e73637265656e20"
      "776f756c642062652069742e";
    const char *chex =
      "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d63dbea"
      "45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b3692ddbd7f2"
      "d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc3ff4def08e4b"
      "7a9de576d26586cec64b6116";
    hex2bin("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f",
            key, 32);
    hex2bin("070000004041424344454647", nonce, 12);
    alen = hex2bin("50515253c0c1c2c3c4c5c6c7", aad, 64);
    plen = hex2bin(phex, pt, 128);
    n = hex2bin(chex, expct, 128);
    check_int("ChaCha20-Poly1305 encrypt",
              chacha20_poly1305_encrypt(key, nonce, aad, (uint)alen, pt,
                                        (uint)plen, ct, tag) == 0);
    check_hex("ChaCha20-Poly1305 ciphertext", ct, n, chex);
    check_hex("ChaCha20-Poly1305 tag", tag, 16,
              "1ae10b594f09e26a7e902ecbd0600691");
    check_int("ChaCha20-Poly1305 decrypt",
              chacha20_poly1305_decrypt(key, nonce, aad, (uint)alen, ct,
                                        (uint)plen, tag, back) == 0 &&
              memcmp(back, pt, (size_t)plen) == 0);
    tag[0] ^= 1;
    check_int("ChaCha20-Poly1305 rejects wrong tag",
              chacha20_poly1305_decrypt(key, nonce, aad, (uint)alen, ct,
                                        (uint)plen, tag, back) != 0);
  }
}

static void
test_gcm(void)
{
  uchar key[16], nonce[12], aad[64], pt[128], ct[128], tag[16], back[128];
  uchar expct[128], exptag[16];
  int alen, plen, n;

  // RFC 8998 A.1 SM4-GCM 测试向量
  {
    const char *p =
      "AAAAAAAAAAAAAAAABBBBBBBBBBBBBBBBCCCCCCCCCCCCCCCCDDDDDDDDDDDDDDDD"
      "EEEEEEEEEEEEEEEEFFFFFFFFFFFFFFFFEEEEEEEEEEEEEEEEAAAAAAAAAAAAAAAA";
    const char *c =
      "17F399F08C67D5EE19D0DC9969C4BB7D5FD46FD3756489069157B282BB200735"
      "D82710CA5C22F0CCFA7CBF93D496AC15A56834CBCF98C397B4024A2691233B8D";
    hex2bin("0123456789ABCDEFFEDCBA9876543210", key, 16);
    hex2bin("00001234567800000000ABCD", nonce, 12);
    alen = hex2bin("FEEDFACEDEADBEEFFEEDFACEDEADBEEFABADDAD2", aad, 64);
    plen = hex2bin(p, pt, 128);
    n = hex2bin(c, expct, 128);
    hex2bin("83DE3541E4C2B58177E065A9BF7B62EC", exptag, 16);
    check_int("RFC8998 SM4-GCM encrypt", sm4_gcm_encrypt(key, nonce, aad,
              (uint)alen, pt, (uint)plen, ct, tag) == 0);
    check_hex("RFC8998 SM4-GCM ciphertext", ct, n, c);
    check_hex("RFC8998 SM4-GCM tag", tag, 16,
              "83DE3541E4C2B58177E065A9BF7B62EC");
    check_int("RFC8998 SM4-GCM decrypt",
              sm4_gcm_decrypt(key, nonce, aad, (uint)alen, ct, (uint)plen,
                              exptag, back) == 0 &&
              memcmp(back, pt, (size_t)plen) == 0);
    tag[0] ^= 0x01;
    check_int("SM4-GCM rejects wrong tag",
              sm4_gcm_decrypt(key, nonce, aad, (uint)alen, ct, (uint)plen,
                              tag, back) != 0);
  }

  // 多长度边界向量（参考实现见 tests/crypto/reference_gcm.py）
  hex2bin("000102030405060708090a0b0c0d0e0f", key, 16);
  hex2bin("0f0e0d0c0b0a090807060504", nonce, 12);
  alen = hex2bin("616263", aad, 64);
  {
    static const struct {
      int len;
      const char *ct;
      const char *tag;
    } vec[] = {
      {0, "-", "86f9701a24189222dd8ff70569713209"},
      {5, "a72ffb6824", "f577f88b249abae1feac023d7a8a280a"},
      {16, "a72ffb682492355bb0bbef7e0a185d23",
       "c2f1b2179445b88ad2be636b763a20cb"},
      {31, "a72ffb682492355bb0bbef7e0a185d23a3832aa844f6c9b36cf99df0b4bfce",
       "0e491c10912079837e306f48504f1c12"},
      {60, "a72ffb682492355bb0bbef7e0a185d23a3832aa844f6c9b36cf99df0b4bfce"
           "28fa2263df4aed2812b71c5576ad1cdc63280661096b9d69922fbcb6bb",
       "f3a07c0bfe4a9cdf28cb19b3e54ccf35"},
      {100, "a72ffb682492355bb0bbef7e0a185d23a3832aa844f6c9b36cf99df0b4bfce"
            "28fa2263df4aed2812b71c5576ad1cdc63280661096b9d69922fbcb6bb7b91f87"
            "18f5de308ec9fd333849f92d8bb1b47e5be4f07525debeda37821e47c411598ac3"
            "d562cc4",
       "faa535ea7aa1d1fa015100dad606f2bb"},
    };
    int i, j;
    for (i = 0; i < (int)(sizeof(vec) / sizeof(vec[0])); i++) {
      int len = vec[i].len;
      for (j = 0; j < len; j++)
        pt[j] = (uchar)((j * 7 + 1) & 0xff);
      n = len == 0 ? 0 : hex2bin(vec[i].ct, expct, 128);
      check_int("SM4-GCM edge encrypt ok",
                sm4_gcm_encrypt(key, nonce, aad, (uint)alen, pt, (uint)len,
                                ct, tag) == 0 && n == len);
      check_int("SM4-GCM edge ciphertext",
                len == 0 || memcmp(ct, expct, (size_t)len) == 0);
      hex2bin(vec[i].tag, exptag, 16);
      check_hex("SM4-GCM edge tag", tag, 16, vec[i].tag);
      check_int("SM4-GCM edge decrypt",
                sm4_gcm_decrypt(key, nonce, aad, (uint)alen, ct, (uint)len,
                                exptag, back) == 0 &&
                (len == 0 || memcmp(back, pt, (size_t)len) == 0));
    }
  }

  // 翻转密文/AAD/nonce 必须认证失败
  memset(pt, 0x5a, sizeof(pt));
  alen = 3;
  {
    uchar a[3] = {1, 2, 3};
    memcpy(aad, a, 3);
  }
  sm4_gcm_encrypt(key, nonce, aad, 3, pt, 40, ct, tag);
  ct[5] ^= 0x80;
  check_int("SM4-GCM rejects tampered ciphertext",
            sm4_gcm_decrypt(key, nonce, aad, 3, ct, 40, tag, back) != 0);
  ct[5] ^= 0x80;
  aad[1] ^= 0x01;
  check_int("SM4-GCM rejects tampered AAD",
            sm4_gcm_decrypt(key, nonce, aad, 3, ct, 40, tag, back) != 0);
  aad[1] ^= 0x01;
  nonce[5] ^= 0x01;
  check_int("SM4-GCM rejects wrong nonce",
            sm4_gcm_decrypt(key, nonce, aad, 3, ct, 40, tag, back) != 0);
  nonce[5] ^= 0x01;
  key[0] ^= 0x01;
  check_int("SM4-GCM rejects wrong key",
            sm4_gcm_decrypt(key, nonce, aad, 3, ct, 40, tag, back) != 0);
}

static void
test_record(void)
{
  struct sec_record_ctx tx, rx;
  uchar pt[SEC_MAX_PLAIN], out[SEC_MAX_PLAIN + 32], back[SEC_MAX_PLAIN + 32];
  uchar type, big[SEC_MAX_PLAIN + 1];
  uint outlen, ptlen, i;
  int r;

  memset(&tx, 0, sizeof(tx));
  memset(&rx, 0, sizeof(rx));
  for (i = 0; i < 16; i++) {
    tx.key[i] = (uchar)i;
    rx.key[i] = (uchar)i;
  }
  tx.iv[0] = rx.iv[0] = 0x11;
  tx.iv[1] = rx.iv[1] = 0x22;
  tx.iv[2] = rx.iv[2] = 0x33;
  tx.iv[3] = rx.iv[3] = 0x44;

  memcpy(pt, "hello secure record", 19);
  r = sec_record_seal(&tx, SEC_REC_APP, pt, 19, out, &outlen);
  check_int("record seal len = 4+19+16", r == SEC_OK && outlen == 39 &&
            tx.seq == 1);
  r = sec_record_open(&rx, out, outlen, &type, back, sizeof(back), &ptlen);
  check_int("record open roundtrip",
            r == SEC_OK && type == SEC_REC_APP && ptlen == 19 &&
            memcmp(back, pt, 19) == 0 && rx.seq == 1);

  // 重放：同一记录再次送入，接收序号已变为 1，必须失败且不推进序号
  r = sec_record_open(&rx, out, outlen, &type, back, sizeof(back), &ptlen);
  check_int("record rejects replay", r == SEC_ERR_AUTH && rx.seq == 1);

  // 篡改密文
  {
    struct sec_record_ctx tx2 = tx, rx2 = rx;
    uchar out2[64];
    uint n2, p2;
    uchar type2;

    memset(&tx2, 0, sizeof(tx2));
    memset(&rx2, 0, sizeof(rx2));
    for (i = 0; i < 16; i++)
      tx2.key[i] = rx2.key[i] = (uchar)i;
    tx2.iv[0] = rx2.iv[0] = 0x11;
    tx2.iv[1] = rx2.iv[1] = 0x22;
    tx2.iv[2] = rx2.iv[2] = 0x33;
    tx2.iv[3] = rx2.iv[3] = 0x44;
    sec_record_seal(&tx2, SEC_REC_APP, pt, 19, out2, &n2);
    out2[7] ^= 0x01;
    r = sec_record_open(&rx2, out2, n2, &type2, back, sizeof(back), &p2);
    check_int("record rejects tampered ciphertext",
              r == SEC_ERR_AUTH && rx2.seq == 0);
    // 正确记录此时仍可接收（失败没有消耗序号）
    out2[7] ^= 0x01;
    r = sec_record_open(&rx2, out2, n2, &type2, back, sizeof(back), &p2);
    check_int("record seq not consumed on auth failure",
              r == SEC_OK && p2 == 19);
    // 截断
    r = sec_record_open(&rx2, out2, n2 - 1, &type2, back, sizeof(back), &p2);
    check_int("record rejects truncated record", r == SEC_ERR_FORMAT);
  }

  // close_notify 记录
  {
    struct sec_record_ctx t3, r3;
    uchar rec[32], t3o;
    uint n3, p3;
    memset(&t3, 0, sizeof(t3));
    memset(&r3, 0, sizeof(r3));
    for (i = 0; i < 16; i++)
      t3.key[i] = r3.key[i] = (uchar)(0xa0 + i);
    t3.iv[0] = r3.iv[0] = 0x55;
    r = sec_record_seal(&t3, SEC_REC_CLOSE, 0, 0, rec, &n3);
    check_int("close_notify seal", r == SEC_OK && n3 == 4 + 16);
    r = sec_record_open(&r3, rec, n3, &t3o, back, sizeof(back), &p3);
    check_int("close_notify open", r == SEC_OK && t3o == SEC_REC_CLOSE &&
              p3 == 0);
  }

  // 超长明文拒绝
  memset(big, 0, sizeof(big));
  r = sec_record_seal(&tx, SEC_REC_APP, big, SEC_MAX_PLAIN + 1, out, &outlen);
  check_int("record rejects oversize plaintext", r == SEC_ERR_TOO_LONG);

  // 最大记录（1024）可往返
  {
    struct sec_record_ctx tx4, rx4;
    uchar out4[SEC_MAX_PLAIN + 32];
    uint n4, p4;
    uchar t4;
    memset(&tx4, 0, sizeof(tx4));
    memset(&rx4, 0, sizeof(rx4));
    for (i = 0; i < 16; i++)
      tx4.key[i] = rx4.key[i] = (uchar)(0x33 + i);
    for (i = 0; i < SEC_MAX_PLAIN; i++)
      pt[i] = (uchar)i;
    r = sec_record_seal(&tx4, SEC_REC_APP, pt, SEC_MAX_PLAIN, out4, &n4);
    r |= sec_record_open(&rx4, out4, n4, &t4, back, sizeof(back), &p4);
    check_int("record max-size roundtrip",
              r == SEC_OK && p4 == SEC_MAX_PLAIN &&
              memcmp(back, pt, SEC_MAX_PLAIN) == 0);
  }

  // AES-128-GCM / ChaCha20-Poly1305 记录层
  {
    static const int ciphers[2] = {
      SEC_CIPHER_AES128_GCM, SEC_CIPHER_CHACHA20_POLY1305,
    };
    int ci;

    for (ci = 0; ci < 2; ci++) {
      struct sec_record_ctx t, r2;
      uchar rec[64], ptext[16], out[48];
      uint rlen, plen;
      uchar tp;

      memset(&t, 0, sizeof(t));
      memset(&r2, 0, sizeof(r2));
      for (i = 0; i < 32; i++)
        t.key[i] = r2.key[i] = (uchar)(0x55 + i);
      t.iv[0] = r2.iv[0] = 0x12;
      t.iv[1] = r2.iv[1] = 0x34;
      t.iv[2] = r2.iv[2] = 0x56;
      t.iv[3] = r2.iv[3] = 0x78;
      t.cipher = r2.cipher = ciphers[ci];
      memcpy(ptext, "intl record test", 16);
      check_int("intl record seal/open",
                sec_record_seal(&t, SEC_REC_APP, ptext, 16, rec, &rlen) ==
                    SEC_OK &&
                sec_record_open(&r2, rec, rlen, &tp, out, sizeof(out),
                                &plen) == SEC_OK &&
                tp == SEC_REC_APP && plen == 16 &&
                memcmp(out, ptext, 16) == 0);
      rec[6] ^= 0x01;
      check_int("intl record rejects tampered ciphertext",
                sec_record_open(&r2, rec, rlen, &tp, out, sizeof(out),
                                &plen) == SEC_ERR_AUTH);
    }
  }
}

// ---------------- 握手（socketpair + fork） ----------------

static int
host_fd_read(void *ctx, uchar *buf, uint len)
{
  int fd = (int)(long)ctx;
  ssize_t n = read(fd, buf, len);
  if (n < 0)
    return -1;
  return (int)n;
}

static int
host_fd_write(void *ctx, uchar *buf, uint len)
{
  int fd = (int)(long)ctx;
  uint off = 0;
  while (off < len) {
    ssize_t n = write(fd, buf + off, len - off);
    if (n <= 0)
      return -1;
    off += (uint)n;
  }
  return (int)len;
}

static void
setup_fields_from_demo(uchar psk[32])
{
  int i;
  for (i = 0; i < 32; i++)
    psk[i] = (uchar)('0' + (i % 10));
}

static int
run_session(const uchar *cpsk, const uchar *spsk, int expect_ok, int suite)
{
  int sv[2], pid, status;

  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
    return -1;
  pid = fork();
  if (pid == 0) {
    struct sec_io io;
    struct sec_chan ch;
    uchar crnd[32], rbuf[128];
    static uchar big[2500];
    const char *msg = "ping over secure channel";
    int r, n, off, recs;
    int fd = sv[1];

    close(sv[0]);
    for (r = 0; r < 32; r++)
      crnd[r] = (uchar)r;
    io.ctx = (void *)(long)fd;
    io.read = host_fd_read;
    io.write = host_fd_write;
    if (suite)
      r = sec_handshake_client_intl(&ch, &io, cpsk, crnd, suite);
    else
      r = sec_handshake_client(&ch, &io, cpsk, crnd);
    if (!expect_ok) {
      sec_destroy(&ch);
      close(fd);
      _exit(r != SEC_OK ? 0 : 1);
    }
    if (r != SEC_OK)
      _exit(2);
    if (sec_send(&ch, &io, (const uchar *)msg, 24) != SEC_OK)
      _exit(3);
    n = sec_recv(&ch, &io, rbuf, sizeof(rbuf));
    if (n <= 0 || memcmp(rbuf, "pong: ping over secure", 22) != 0)
      _exit(4);

    // 2500 字节跨 3 条记录（1024 + 1024 + 452）
    for (r = 0; r < 2500; r++)
      big[r] = (uchar)((r * 13 + 7) & 0xff);
    if (sec_send(&ch, &io, big, 2500) != SEC_OK)
      _exit(6);
    off = 0;
    recs = 0;
    while (off < 2500) {
      n = sec_recv(&ch, &io, big + off, (uint)(2500 - off));
      if (n <= 0)
        _exit(7);
      recs++;
      for (r = 0; r < n; r++)
        if (big[off + r] != (uchar)(((off + r) * 13 + 7) & 0xff))
          _exit(8);
      off += n;
    }
    if (recs != 3)
      _exit(9);

    n = sec_recv(&ch, &io, rbuf, sizeof(rbuf));
    if (n != 0)
      _exit(5);
    sec_close(&ch, &io);
    sec_destroy(&ch);
    close(fd);
    _exit(0);
  }
  close(sv[1]);
  {
    struct sec_io io;
    struct sec_chan ch;
    uchar srnd[32], rbuf[128], reply[160];
    static uchar big[2500];
    int r, n, i, off, recs;
    int fd = sv[0];

    for (i = 0; i < 32; i++)
      srnd[i] = (uchar)(0x80 + i);
    io.ctx = (void *)(long)fd;
    io.read = host_fd_read;
    io.write = host_fd_write;
    if (suite)
      r = sec_handshake_server_intl(&ch, &io, spsk, srnd, suite);
    else
      r = sec_handshake_server(&ch, &io, spsk, srnd);
    if (!expect_ok) {
      sec_destroy(&ch);
      close(fd);
      wait(&status);
      return (r != SEC_OK && status == 0) ? 0 : -1;
    }
    if (r != SEC_OK) {
      close(fd);
      wait(&status);
      return -1;
    }
    n = sec_recv(&ch, &io, rbuf, sizeof(rbuf));
    if (n != 24) {
      sec_destroy(&ch);
      close(fd);
      wait(&status);
      return -1;
    }
    memcpy(reply, "pong: ", 6);
    memcpy(reply + 6, rbuf, (size_t)n);
    r = sec_send(&ch, &io, reply, (uint)(6 + n));

    // 接收 2500 字节（3 条记录），校验后原样回显
    off = 0;
    recs = 0;
    while (r == SEC_OK && off < 2500) {
      n = sec_recv(&ch, &io, big + off, (uint)(2500 - off));
      if (n <= 0) {
        r = SEC_ERR_IO;
        break;
      }
      recs++;
      for (i = 0; i < n; i++)
        if (big[off + i] != (uchar)(((off + i) * 13 + 7) & 0xff))
          r = SEC_ERR_AUTH;
      off += n;
    }
    if (r == SEC_OK && (off != 2500 || recs != 3))
      r = SEC_ERR_FORMAT;
    if (r == SEC_OK)
      r = sec_send(&ch, &io, big, 2500);
    if (r == SEC_OK)
      r = sec_close(&ch, &io);
    sec_destroy(&ch);
    close(fd);
    wait(&status);
    return (r == SEC_OK && status == 0) ? 0 : -1;
  }
}

static int
run_sm2_session(const uchar *cpriv, const uchar *spub, const uchar *spriv,
                const uchar *cpub, int expect_ok, int kex)
{
  int sv[2], pid, status;

  if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
    return -1;
  pid = fork();
  if (pid == 0) {
    struct sec_io io;
    struct sec_chan ch;
    uchar crnd[32], rbuf[16];
    int r, n, fd = sv[1];

    close(sv[0]);
    for (r = 0; r < 32; r++)
      crnd[r] = (uchar)r;
    io.ctx = (void *)(long)fd;
    io.read = host_fd_read;
    io.write = host_fd_write;
    if (kex)
      r = sec_handshake_client_sm2kex(&ch, &io, cpriv, spub, crnd);
    else
      r = sec_handshake_client_sm2(&ch, &io, cpriv, spub, crnd);
    if (!expect_ok) {
      sec_destroy(&ch);
      close(fd);
      _exit(r != SEC_OK ? 0 : 1);
    }
    if (r != SEC_OK)
      _exit(2);
    if (sec_send(&ch, &io, (const uchar *)"ping", 4) != SEC_OK)
      _exit(3);
    n = sec_recv(&ch, &io, rbuf, sizeof(rbuf));
    if (n != 4 || memcmp(rbuf, "pong", 4) != 0)
      _exit(4);
    n = sec_recv(&ch, &io, rbuf, sizeof(rbuf));
    if (n != 0)
      _exit(5);
    sec_destroy(&ch);
    close(fd);
    _exit(0);
  }
  close(sv[1]);
  {
    struct sec_io io;
    struct sec_chan ch;
    uchar srnd[32], rbuf[16];
    int r, n, i, fd = sv[0];

    for (i = 0; i < 32; i++)
      srnd[i] = (uchar)(0x80 + i);
    io.ctx = (void *)(long)fd;
    io.read = host_fd_read;
    io.write = host_fd_write;
    if (kex)
      r = sec_handshake_server_sm2kex(&ch, &io, spriv, cpub, srnd);
    else
      r = sec_handshake_server_sm2(&ch, &io, spriv, cpub, srnd);
    if (!expect_ok) {
      sec_destroy(&ch);
      close(fd);
      wait(&status);
      return (r != SEC_OK && status == 0) ? 0 : -1;
    }
    if (r != SEC_OK) {
      close(fd);
      wait(&status);
      return -1;
    }
    n = sec_recv(&ch, &io, rbuf, sizeof(rbuf));
    if (n != 4 || memcmp(rbuf, "ping", 4) != 0) {
      sec_destroy(&ch);
      close(fd);
      wait(&status);
      return -1;
    }
    r = sec_send(&ch, &io, (const uchar *)"pong", 4);
    if (r == SEC_OK)
      r = sec_close(&ch, &io);
    sec_destroy(&ch);
    close(fd);
    wait(&status);
    return (r == SEC_OK && status == 0) ? 0 : -1;
  }
}

static void
test_handshake(void)
{
  uchar psk[32], bad[32];
  uchar cseed[32], sseed[32];
  uchar cpriv[32], cpub[65], spriv[32], spub[65];
  int i;

  setup_fields_from_demo(psk);
  for (i = 0; i < 32; i++)
    bad[i] = psk[i];
  bad[0] ^= 0x01;

  check_int("handshake + data + close_notify (socketpair)",
            run_session(psk, psk, 1, 0) == 0);
  check_int("handshake rejects wrong PSK (both sides)",
            run_session(bad, psk, 0, 0) == 0);
  check_int("AES-128-GCM+SHA256 handshake + data (socketpair)",
            run_session(psk, psk, 1, SEC_SUITE_PSK_AES128_GCM_SHA256) == 0);
  check_int("ChaCha20-Poly1305+SHA256 handshake + data (socketpair)",
            run_session(psk, psk, 1,
                        SEC_SUITE_PSK_CHACHA20_POLY1305_SHA256) == 0);

  for (i = 0; i < 32; i++) {
    cseed[i] = (uchar)i;
    sseed[i] = (uchar)(0x40 + i);
  }
  sm2_keygen_from_seed(cseed, cpriv, cpub);
  sm2_keygen_from_seed(sseed, spriv, spub);
  check_int("SM2 handshake + data + close_notify (socketpair)",
            run_sm2_session(cpriv, spub, spriv, cpub, 1, 0) == 0);
  check_int("SM2 handshake rejects wrong server pubkey",
            run_sm2_session(cpriv, cpub, spriv, cpub, 0, 0) == 0);
  check_int("SM2-KEX handshake + data + close_notify (socketpair)",
            run_sm2_session(cpriv, spub, spriv, cpub, 1, 1) == 0);
}

int
main(void)
{
  // 双方都发 close_notify 时，后写的一方可能遇到 peer 已关闭的 socket；
  // 宿主机测试忽略 SIGPIPE，让 write 返回错误（xv6 没有信号，不受影响）。
  signal(SIGPIPE, SIG_IGN);

  test_sm3();
  test_hmac_hkdf();
  test_sm4();
  test_sm2();
  test_sm2_kex();
  test_sha256();
  test_intl_aead();
  test_gcm();
  test_record();
  test_handshake();
  printf("\nhost_test: %d/%d checks passed\n", checks_run - checks_fail,
         checks_run);
  return checks_fail ? 1 : 0;
}
