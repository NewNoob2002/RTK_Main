#include "DevProtoAlarmV2.h"
#include <assert.h>
#include <string.h>
int main(void)
{
    uint8_t b[40] = {0};
    {
        spk_status_t x = {0}, y = {0};
        memset(&x, 1, sizeof x);

        assert(!spk_encode_status(&x, b, 23));
        assert(spk_encode_status(&x, b, sizeof b) == 24);
        assert(!spk_decode_status(b, 23, &y));
        assert(spk_decode_status(b, 24, &y));
        assert(spk_decode_status(b, sizeof b, &y));
        uint8_t out[24];
        assert(spk_encode_status(&y, out, sizeof out) == 24);
        assert(!memcmp(out, b, 24));
        dev_proto_alarm_status_t old;
        assert(dev_proto_alarm_decode_status(b, 24, &old) && old.seq == 257 &&
               old.uptime_ms == 0x01010101);
    }
    {
        spk_heartbeat_t x = {0}, y = {0};
        memset(&x, 1, sizeof x);

        assert(!spk_encode_heartbeat(&x, b, 7));
        assert(spk_encode_heartbeat(&x, b, sizeof b) == 8);
        assert(!spk_decode_heartbeat(b, 7, &y));
        assert(spk_decode_heartbeat(b, 8, &y));
        assert(spk_decode_heartbeat(b, sizeof b, &y));
        uint8_t out[8];
        assert(spk_encode_heartbeat(&y, out, sizeof out) == 8);
        assert(!memcmp(out, b, 8));
    }
    {
        spk_hello_t x = {0}, y = {0};
        memset(&x, 1, sizeof x);

        assert(!spk_encode_hello(&x, b, 35));
        assert(spk_encode_hello(&x, b, sizeof b) == 36);
        assert(!spk_decode_hello(b, 35, &y));
        assert(spk_decode_hello(b, 36, &y));
        assert(spk_decode_hello(b, sizeof b, &y));
        uint8_t out[36];
        assert(spk_encode_hello(&y, out, sizeof out) == 36);
        assert(!memcmp(out, b, 36));
    }
    {
        spk_accept_t x = {0}, y = {0};
        memset(&x, 1, sizeof x);

        assert(!spk_encode_accept(&x, b, 31));
        assert(spk_encode_accept(&x, b, sizeof b) == 32);
        assert(!spk_decode_accept(b, 31, &y));
        assert(spk_decode_accept(b, 32, &y));
        assert(spk_decode_accept(b, sizeof b, &y));
        uint8_t out[32];
        assert(spk_encode_accept(&y, out, sizeof out) == 32);
        assert(!memcmp(out, b, 32));
    }
    {
        spk_params_t x = {0}, y = {0};
        memset(&x, 1, sizeof x);

        assert(!spk_encode_params(&x, b, 15));
        assert(spk_encode_params(&x, b, sizeof b) == 16);
        assert(!spk_decode_params(b, 15, &y));
        assert(spk_decode_params(b, 16, &y));
        assert(spk_decode_params(b, sizeof b, &y));
        uint8_t out[16];
        assert(spk_encode_params(&y, out, sizeof out) == 16);
        assert(!memcmp(out, b, 16));
        b[0] = 101;
        assert(!spk_decode_params(b, 16, &y));
        b[0] = 80;
        b[7] = 61;
        assert(!spk_decode_params(b, 16, &y));
        b[7] = 0;
        b[8] = 101;
        assert(!spk_decode_params(b, 16, &y));
    }
    {
        spk_test_t x = {0}, y = {0};
        memset(&x, 1, sizeof x);
        x.seconds = 60;
        assert(!spk_encode_test(&x, b, 3));
        assert(spk_encode_test(&x, b, sizeof b) == 4);
        assert(!spk_decode_test(b, 3, &y));
        assert(spk_decode_test(b, 4, &y));
        assert(spk_decode_test(b, sizeof b, &y));
        uint8_t out[4];
        assert(spk_encode_test(&y, out, sizeof out) == 4);
        assert(!memcmp(out, b, 4));
    }
    {
        spk_control_t x = {0}, y = {0};
        memset(&x, 1, sizeof x);

        assert(!spk_encode_control(&x, b, 3));
        assert(spk_encode_control(&x, b, sizeof b) == 4);
        assert(!spk_decode_control(b, 3, &y));
        assert(spk_decode_control(b, 4, &y));
        assert(spk_decode_control(b, sizeof b, &y));
        uint8_t out[4];
        assert(spk_encode_control(&y, out, sizeof out) == 4);
        assert(!memcmp(out, b, 4));
    }
    return 0;
}
