#include "DevProtoAlarmV2.h"
#include <assert.h>
#include <string.h>

static void assert_wire(const uint8_t *actual, const uint8_t *expected, size_t size)
{
    assert(memcmp(actual, expected, size) == 0);
}

int main(void)
{
    uint8_t b[40] = {0};
    {
        const uint8_t wire[24] = {
            0x34U, 0x12U, 0x01U, 0x02U, 0x04U, 0x57U, 0x0FU, 0x00U,
            0xEFU, 0xCDU, 0xABU, 0x89U, 0x00U, 0x00U, 0x00U, 0x00U,
            0x04U, 0xFEU, 0x78U, 0x56U, 0x34U, 0x12U, 0x03U, 0x00U,
        };
        spk_status_t x = {
            .base = {
                .seq = 0x1234U,
                .state = 1U,
                .level = 2U,
                .fix_quality = 4U,
                .battery_pct = 87U,
                .flags = 0x0FU,
                .uptime_ms = 0x89ABCDEFU,
            },
            .reason = 4U,
            .fence_id = 0xFEU,
            .event_id = 0x5678U,
            .mute_left_s = 0x1234U,
            .sound = 3U,
        };
        spk_status_t y = {0};

        assert(spk_encode_status(&x, b, 23U) == 0U);
        assert(spk_encode_status(&x, b, sizeof b) == 24U);
        assert_wire(b, wire, sizeof wire);
        assert(!spk_decode_status(wire, 23U, &y));
        assert(spk_decode_status(wire, 24U, &y));
        assert(y.base.seq == 0x1234U && y.base.state == 1U && y.base.level == 2U &&
               y.base.fix_quality == 4U && y.base.battery_pct == 87U &&
               y.base.flags == 0x0FU && y.base.uptime_ms == 0x89ABCDEFU &&
               y.reason == 4U && y.fence_id == 0xFEU && y.event_id == 0x5678U &&
               y.mute_left_s == 0x1234U && y.sound == 3U);
        memcpy(b, wire, sizeof wire);
        b[24] = 0xA5U;
        assert(spk_decode_status(b, 25U, &y));
        dev_proto_alarm_status_t old;
        assert(dev_proto_alarm_decode_status(b, 24, &old) && old.seq == 0x1234U &&
               old.uptime_ms == 0x89ABCDEFU);
    }
    {
        const uint8_t wire[8] = {
            0x34U, 0x12U, 0x57U, 0x02U, 0x0DU, 0x00U, 0x00U, 0x00U,
        };
        spk_heartbeat_t x = {
            .base = {.seq = 0x1234U, .battery_pct = 87U, .local_state = 2U},
            .power_flags = 0x0DU,
        };
        spk_heartbeat_t y = {0};

        assert(spk_encode_heartbeat(&x, b, 7U) == 0U);
        assert(spk_encode_heartbeat(&x, b, sizeof b) == 8U);
        assert_wire(b, wire, sizeof wire);
        assert(!spk_decode_heartbeat(wire, 7U, &y));
        assert(spk_decode_heartbeat(wire, 8U, &y));
        assert(y.base.seq == 0x1234U && y.base.battery_pct == 87U &&
               y.base.local_state == 2U && y.power_flags == 0x0DU);
        memcpy(b, wire, sizeof wire);
        b[8] = 0xA5U;
        assert(spk_decode_heartbeat(b, 9U, &y));
    }
    {
        const uint8_t wire[36] = {
            0x02U, 0x01U, 0x71U, 0x01U,
            0x46U, 0x57U, 0x2DU, 0x31U, 0x32U, 0x2EU, 0x33U, 0x34U,
            0x2EU, 0x35U, 0x36U, 0x41U,
            0x53U, 0x4EU, 0x2DU, 0x30U, 0x31U, 0x32U, 0x33U, 0x34U,
            0x35U, 0x36U, 0x37U, 0x38U, 0x39U, 0x41U, 0x42U, 0x43U,
            0x04U, 0x00U, 0x00U, 0x00U,
        };
        spk_hello_t x = {
            .version = 2U,
            .device = 1U,
            .caps = 0x0171U,
            .tone_count = 4U,
        };
        spk_hello_t y = {0};
        memcpy(x.fw, "FW-12.34.56A", sizeof x.fw);
        memcpy(x.serial, "SN-0123456789ABC", sizeof x.serial);

        assert(spk_encode_hello(&x, b, 35U) == 0U);
        assert(spk_encode_hello(&x, b, sizeof b) == 36U);
        assert_wire(b, wire, sizeof wire);
        assert(!spk_decode_hello(wire, 35U, &y));
        assert(spk_decode_hello(wire, 36U, &y));
        assert(y.version == 2U && y.device == 1U && y.caps == 0x0171U &&
               y.tone_count == 4U && !memcmp(y.fw, "FW-12.34.56A", sizeof y.fw) &&
               !memcmp(y.serial, "SN-0123456789ABC", sizeof y.serial));
        memcpy(b, wire, sizeof wire);
        b[36] = 0xA5U;
        assert(spk_decode_hello(b, 37U, &y));
    }
    {
        const uint8_t wire[32] = {
            0x02U, 0x01U, 0x01U, 0x00U,
            0x46U, 0x57U, 0x2DU, 0x31U, 0x32U, 0x2EU, 0x33U, 0x34U,
            0x2EU, 0x35U, 0x36U, 0x41U,
            0x53U, 0x4EU, 0x2DU, 0x30U, 0x31U, 0x32U, 0x33U, 0x34U,
            0x35U, 0x36U, 0x37U, 0x38U, 0x39U, 0x41U, 0x42U, 0x43U,
        };
        spk_accept_t x = {
            .version = 2U,
            .accepted = 1U,
            .caps = 0x0001U,
        };
        spk_accept_t y = {0};
        memcpy(x.fw, "FW-12.34.56A", sizeof x.fw);
        memcpy(x.serial, "SN-0123456789ABC", sizeof x.serial);

        assert(spk_encode_accept(&x, b, 31U) == 0U);
        assert(spk_encode_accept(&x, b, sizeof b) == 32U);
        assert_wire(b, wire, sizeof wire);
        assert(!spk_decode_accept(wire, 31U, &y));
        assert(spk_decode_accept(wire, 32U, &y));
        assert(y.version == 2U && y.accepted == 1U && y.caps == 0x0001U &&
               !memcmp(y.fw, "FW-12.34.56A", sizeof y.fw) &&
               !memcmp(y.serial, "SN-0123456789ABC", sizeof y.serial));
        memcpy(b, wire, sizeof wire);
        b[32] = 0xA5U;
        assert(spk_decode_accept(b, 33U, &y));
        x.accepted = 2U;
        assert(spk_encode_accept(&x, b, sizeof b) == 0U);
        memcpy(b, wire, sizeof wire);
        b[1] = 2U;
        assert(!spk_decode_accept(b, sizeof wire, &y));
    }
    {
        const uint8_t wire[16] = {
            0x50U, 0x02U, 0x05U, 0x07U, 0x2CU, 0x01U, 0x04U, 0x0FU,
            0xFFU, 0x01U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U,
        };
        spk_params_t x = {
            .volume = 80U,
            .tones = {2U, 5U, 7U},
            .mute_s = 300U,
            .lost_tone = 4U,
            .delay_s = 15U,
            .lost_volume = 0xFFU,
            .led = 1U,
            .vibrate = 0U,
        };
        spk_params_t y = {0};
        uint8_t bad[16];

        assert(spk_encode_params(&x, b, 15U) == 0U);
        assert(spk_encode_params(&x, b, sizeof b) == 16U);
        assert_wire(b, wire, sizeof wire);
        assert(!spk_decode_params(wire, 15U, &y));
        assert(spk_decode_params(wire, 16U, &y));
        assert(y.volume == 80U && y.tones[0] == 2U && y.tones[1] == 5U &&
               y.tones[2] == 7U && y.mute_s == 300U && y.lost_tone == 4U &&
               y.delay_s == 15U && y.lost_volume == 0xFFU && y.led == 1U &&
               y.vibrate == 0U);
        memcpy(b, wire, sizeof wire);
        b[16] = 0xA5U;
        assert(spk_decode_params(b, 17U, &y));
        memcpy(bad, wire, sizeof bad);
        bad[0] = 101U;
        assert(!spk_decode_params(bad, sizeof bad, &y));
        memcpy(bad, wire, sizeof bad);
        bad[7] = 61U;
        assert(!spk_decode_params(bad, sizeof bad, &y));
        memcpy(bad, wire, sizeof bad);
        bad[8] = 101U;
        assert(!spk_decode_params(bad, sizeof bad, &y));
    }
    {
        const uint8_t wire[4] = {0x03U, 0xFFU, 0x3CU, 0x00U};
        spk_test_t x = {.tone = 3U, .volume = 0xFFU, .seconds = 60U};
        spk_test_t y = {0};
        uint8_t bad[4];

        assert(spk_encode_test(&x, b, 3U) == 0U);
        assert(spk_encode_test(&x, b, sizeof b) == 4U);
        assert_wire(b, wire, sizeof wire);
        assert(!spk_decode_test(wire, 3U, &y));
        assert(spk_decode_test(wire, 4U, &y));
        assert(y.tone == 3U && y.volume == 0xFFU && y.seconds == 60U);
        memcpy(b, wire, sizeof wire);
        b[4] = 0xA5U;
        assert(spk_decode_test(b, 5U, &y));
        x.volume = 101U;
        assert(spk_encode_test(&x, b, sizeof b) == 0U);
        x.volume = 0xFFU;
        x.seconds = 61U;
        assert(spk_encode_test(&x, b, sizeof b) == 0U);
        memcpy(bad, wire, sizeof bad);
        bad[1] = 101U;
        assert(!spk_decode_test(bad, sizeof bad, &y));
        memcpy(bad, wire, sizeof bad);
        bad[2] = 61U;
        assert(!spk_decode_test(bad, sizeof bad, &y));
    }
    {
        const uint8_t wire[4] = {0x02U, 0x00U, 0x2CU, 0x01U};
        spk_control_t x = {.event = 2U, .seconds = 300U};
        spk_control_t y = {0};
        uint8_t bad[4];

        assert(spk_encode_control(&x, b, 3U) == 0U);
        assert(spk_encode_control(&x, b, sizeof b) == 4U);
        assert_wire(b, wire, sizeof wire);
        assert(!spk_decode_control(wire, 3U, &y));
        assert(spk_decode_control(wire, 4U, &y));
        assert(y.event == 2U && y.seconds == 300U);
        memcpy(b, wire, sizeof wire);
        b[4] = 0xA5U;
        assert(spk_decode_control(b, 5U, &y));
        x.event = 0U;
        assert(spk_encode_control(&x, b, sizeof b) == 0U);
        x.event = 5U;
        assert(spk_encode_control(&x, b, sizeof b) == 0U);
        memcpy(bad, wire, sizeof bad);
        bad[0] = 0U;
        assert(!spk_decode_control(bad, sizeof bad, &y));
        bad[0] = 5U;
        assert(!spk_decode_control(bad, sizeof bad, &y));
    }
    return 0;
}
