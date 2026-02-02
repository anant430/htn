#include "htn/proto.h"
#include "munit.h"

#include <string.h>

/* The header is the one thing both ends must agree on byte for byte, so the
 * encoder is pinned against a literal wire image rather than against itself. */
static MunitResult test_encode_wire_image(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    htn_header_t h = {HTN_MAGIC, HTN_VERSION, HTN_ECHO, 0x01020304u};
    uint8_t w[HTN_HDR_SIZE];
    htn_header_encode(&h, w);

    const uint8_t expect[HTN_HDR_SIZE] = {
        0x48, 0x54,            /* magic 'H','T' big-endian */
        0x01,                  /* version */
        0x03,                  /* type = ECHO */
        0x01, 0x02, 0x03, 0x04 /* payload_len big-endian */
    };
    munit_assert_memory_equal(HTN_HDR_SIZE, w, expect);
    return MUNIT_OK;
}

static MunitResult test_roundtrip(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    htn_header_t in = {HTN_MAGIC, HTN_VERSION, HTN_PING, 0}, out;
    uint8_t w[HTN_HDR_SIZE];
    htn_header_encode(&in, w);
    munit_assert_int(htn_header_decode(w, &out), ==, 0);
    munit_assert_uint16(out.magic, ==, HTN_MAGIC);
    munit_assert_uint8(out.ver, ==, HTN_VERSION);
    munit_assert_uint8(out.type, ==, HTN_PING);
    munit_assert_uint32(out.payload_len, ==, 0);
    return MUNIT_OK;
}

static MunitResult test_rejects(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    htn_header_t out;

    uint8_t bad_magic[HTN_HDR_SIZE] = {0xDE, 0xAD, 1, HTN_PING, 0, 0, 0, 0};
    munit_assert_int(htn_header_decode(bad_magic, &out), ==, -1);

    uint8_t bad_ver[HTN_HDR_SIZE] = {0x48, 0x54, 99, HTN_PING, 0, 0, 0, 0};
    munit_assert_int(htn_header_decode(bad_ver, &out), ==, -1);

    htn_header_t big = {HTN_MAGIC, HTN_VERSION, HTN_ECHO, HTN_MAX_PAYLOAD + 1};
    uint8_t w[HTN_HDR_SIZE];
    htn_header_encode(&big, w);
    munit_assert_int(htn_header_decode(w, &out), ==, -1);
    return MUNIT_OK;
}

static MunitResult test_type_names(const MunitParameter p[], void *f) {
    (void)p;
    (void)f;
    munit_assert_string_equal(htn_type_name(HTN_PING), "PING");
    munit_assert_string_equal(htn_type_name(HTN_PONG), "PONG");
    munit_assert_string_equal(htn_type_name(HTN_ECHO), "ECHO");
    munit_assert_string_equal(htn_type_name(HTN_ERROR), "ERROR");
    munit_assert_string_equal(htn_type_name(77), "?");
    return MUNIT_OK;
}

static MunitTest tests[] = {
    {"/encode_wire_image", test_encode_wire_image, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/roundtrip", test_roundtrip, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/rejects", test_rejects, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {"/type_names", test_type_names, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
    {NULL, NULL, NULL, NULL, MUNIT_TEST_OPTION_NONE, NULL},
};
static const MunitSuite suite = {"/proto", tests, NULL, 1, MUNIT_SUITE_OPTION_NONE};
int main(int argc, char *argv[]) {
    return munit_suite_main(&suite, NULL, argc, argv);
}
