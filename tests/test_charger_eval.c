/* @@@LICENSE
*
*      Copyright (c) 2026 Herman van Hazendonk <github.com@herrie.org>
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
* http://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*
* LICENSE@@@ */

/*
 * charger_eval.h is what every charger signal and reply is derived from.
 * These pin down that the derived views agree with each other for each
 * shape nyx's charger module produces, and that the change test that gates
 * a broadcast sees the edges it must. Host-runnable: tests/run-host-tests.sh
 */

#include <glib.h>
#include <string.h>

#include "../batteryd/charging/charger_eval.h"

static nyx_charger_status_t make(int connected, int powered, bool charging)
{
    nyx_charger_status_t s;

    memset(&s, 0, sizeof(s));
    s.connected = connected;
    s.powered = powered;
    s.is_charging = charging;
    return s;
}

/* nothing at all */
static void test_none(void)
{
    nyx_charger_status_t s = make(0, 0, false);
    charger_view_t v = charger_view(&s, false);

    g_assert_false(v.wired);
    g_assert_false(v.dock);
    g_assert_false(v.any);
    g_assert_false(v.charging);
    g_assert_cmpstr(charger_view_type(&v), ==, "none");
}

/* the USB slot: a PC, as nyx reports pc_port on sargo */
static void test_usb_slot(void)
{
    nyx_charger_status_t s = make(NYX_CHARGER_PC_CONNECTED, NYX_CHARGER_USB_POWERED, true);
    charger_view_t v = charger_view(&s, false);

    g_assert_true(v.wired);
    g_assert_false(v.dock);
    g_assert_true(v.any);
    g_assert_cmpstr(charger_view_type(&v), ==, "usb");
}

/*
 * The AC slot: how nyx reports sargo's "usb" node on a wall charger. Used to
 * be USBConnected:false / connected:true, i.e. the display manager saw no
 * charger while sleepd saw one.
 */
static void test_ac_slot_is_wired(void)
{
    nyx_charger_status_t s = make(NYX_CHARGER_WALL_CONNECTED, NYX_CHARGER_DIRECT_POWERED, true);
    charger_view_t v = charger_view(&s, false);

    g_assert_true(v.wired);
    g_assert_false(v.dock);
    g_assert_true(v.any);
    g_assert_cmpstr(charger_view_type(&v), ==, "usb");
}

/* an inductive dock, powered */
static void test_dock(void)
{
    nyx_charger_status_t s = make(NYX_CHARGER_INDUCTIVE_CONNECTED, NYX_CHARGER_INDUCTIVE_POWERED, true);
    charger_view_t v = charger_view(&s, false);

    g_assert_false(v.wired);
    g_assert_true(v.dock);
    g_assert_true(v.any);
    g_assert_cmpstr(charger_view_type(&v), ==, "inductive");
}

/* only a Touch/Wireless node online: nyx sets no flag but says charging */
static void test_unclassified_supply_counts(void)
{
    nyx_charger_status_t s = make(0, 0, true);
    charger_view_t v = charger_view(&s, false);

    g_assert_false(v.wired);
    g_assert_false(v.dock);
    g_assert_true(v.any);
    g_assert_true(v.charging);
}

/* the gate: an unplug is a difference, a repeat is not */
static void test_differs(void)
{
    nyx_charger_status_t on = make(NYX_CHARGER_PC_CONNECTED, NYX_CHARGER_USB_POWERED, true);
    nyx_charger_status_t off = make(0, 0, false);
    nyx_charger_status_t wall = make(NYX_CHARGER_WALL_CONNECTED, NYX_CHARGER_DIRECT_POWERED, true);
    charger_view_t von = charger_view(&on, false);
    charger_view_t voff = charger_view(&off, false);
    charger_view_t vwall = charger_view(&wall, false);

    g_assert_true(charger_view_differs(&von, &voff));
    g_assert_true(charger_view_differs(&voff, &von));
    g_assert_false(charger_view_differs(&von, &von));
    g_assert_false(charger_view_differs(&voff, &voff));

    /* pc_port dropping while usb still reads online is not an unplug */
    g_assert_false(charger_view_differs(&von, &vwall));
}

/*
 * What makes a battery full: 100%, and no more than the threshold going in on
 * either reading. Not the driver's word for it - sec_battery says
 * "Discharging" at 100% and 0 mA.
 */
static void test_battery_full(void)
{
    /* 100% and nothing going in */
    g_assert_true(charger_battery_full(true, 100, 0, 0, false));
    /* right on the threshold still counts, one over does not */
    g_assert_true(charger_battery_full(true, 100, CHARGER_BATTERY_FULL_MAX_MA,
                                       CHARGER_BATTERY_FULL_MAX_MA, false));
    g_assert_false(charger_battery_full(true, 100, CHARGER_BATTERY_FULL_MAX_MA + 1, 0, false));
    g_assert_false(charger_battery_full(true, 100, 0, CHARGER_BATTERY_FULL_MAX_MA + 1, false));
    /* 100% but still topping off */
    g_assert_false(charger_battery_full(true, 100, 300, 280, false));
    /* 100% and draining (off the charger, or on one too weak to keep up) */
    g_assert_true(charger_battery_full(true, 100, -250, -240, false));
    /* a gauge that overshoots */
    g_assert_true(charger_battery_full(true, 101, 0, 0, false));
    /* not 100% yet, however little goes in */
    g_assert_false(charger_battery_full(true, 99, 0, 0, false));
    g_assert_false(charger_battery_full(true, 0, 0, 0, false));
    /* no battery */
    g_assert_false(charger_battery_full(false, 100, 0, 0, false));
}

/* Once full, full until the level drops: a top-off current does not flip it. */
static void test_battery_full_latches(void)
{
    bool full = false;

    full = charger_battery_full(true, 100, 300, 300, full);
    g_assert_false(full);
    full = charger_battery_full(true, 100, 40, 45, full);
    g_assert_true(full);
    /* the taper wanders back over the threshold, then top-off restarts */
    full = charger_battery_full(true, 100, 60, 45, full);
    g_assert_true(full);
    full = charger_battery_full(true, 100, 400, 200, full);
    g_assert_true(full);
    /* the level drops: no longer full, whatever the current */
    full = charger_battery_full(true, 99, 0, 0, full);
    g_assert_false(full);
    /* and back at 100% it has to earn it again */
    full = charger_battery_full(true, 100, 400, 200, full);
    g_assert_false(full);
    full = charger_battery_full(true, 100, 10, 10, full);
    g_assert_true(full);
    /* the battery is pulled */
    full = charger_battery_full(false, 100, 0, 0, full);
    g_assert_false(full);
}

/*
 * webOS-ports/meta-webos-ports#858: a full battery on a charger. "Charging"
 * has to stay set - systemui reads a connected supply that is not Charging as
 * a charger too weak to charge from, and warned about it at 100% - and the
 * full battery is said beside it.
 */
static void test_full_keeps_charging(void)
{
    /* mako on a PC port offering more than 500 mA: only pm8921-dc is online */
    nyx_charger_status_t s = make(NYX_CHARGER_WALL_CONNECTED, NYX_CHARGER_DIRECT_POWERED, true);
    charger_view_t v = charger_view(&s, true);

    g_assert_true(v.wired);
    g_assert_true(v.any);
    g_assert_true(v.charging);
    g_assert_true(v.full);

    s = make(NYX_CHARGER_PC_CONNECTED, NYX_CHARGER_USB_POWERED, true);
    v = charger_view(&s, true);
    g_assert_true(v.charging);
    g_assert_true(v.full);

    /* an unclassified supply */
    s = make(0, 0, true);
    v = charger_view(&s, true);
    g_assert_true(v.any);
    g_assert_true(v.charging);
    g_assert_true(v.full);
}

/*
 * The display manager counts an inductive dock as connected only while
 * DockConnected and Charging are both set, so a full battery must not clear
 * Charging on the dock either, or filling up reads as being lifted off.
 */
static void test_full_on_dock_keeps_charging(void)
{
    nyx_charger_status_t s = make(NYX_CHARGER_INDUCTIVE_CONNECTED, NYX_CHARGER_INDUCTIVE_POWERED, true);
    charger_view_t v = charger_view(&s, true);

    g_assert_true(v.dock);
    g_assert_true(v.charging);
    g_assert_true(v.full);
    g_assert_cmpstr(charger_view_type(&v), ==, "inductive");
}

/* A full battery never invents a charger, and off a charger nothing is "Full". */
static void test_full_without_charger(void)
{
    nyx_charger_status_t s = make(0, 0, false);
    charger_view_t full = charger_view(&s, true);
    charger_view_t not_full = charger_view(&s, false);

    g_assert_false(full.any);
    g_assert_false(full.wired);
    g_assert_false(full.charging);
    g_assert_false(full.full);
    g_assert_cmpstr(charger_view_type(&full), ==, "none");

    /* dropping to 99% on battery is not a charger change to broadcast */
    g_assert_false(charger_view_differs(&full, &not_full));
}

/* A dock the device is not seated on: connected, delivering nothing. */
static void test_full_on_unpowered_dock(void)
{
    nyx_charger_status_t s = make(NYX_CHARGER_INDUCTIVE_CONNECTED, 0, false);
    charger_view_t v = charger_view(&s, true);

    g_assert_true(v.dock);
    g_assert_false(v.charging);
    g_assert_true(v.full);
}

/* Filling up, and dropping back, on a charger are both worth a broadcast. */
static void test_differs_on_full(void)
{
    nyx_charger_status_t on = make(NYX_CHARGER_WALL_CONNECTED, NYX_CHARGER_DIRECT_POWERED, true);
    nyx_charger_status_t off = make(0, 0, false);
    charger_view_t charging = charger_view(&on, false);
    charger_view_t full = charger_view(&on, true);
    charger_view_t unplugged = charger_view(&off, true);

    g_assert_true(charger_view_differs(&charging, &full));
    g_assert_true(charger_view_differs(&full, &charging));
    g_assert_false(charger_view_differs(&full, &full));
    /* pulling the cable from a full battery */
    g_assert_true(charger_view_differs(&full, &unplugged));
}

static void assert_payload(const nyx_charger_status_t *s, bool battery_full, const char *name,
                           bool with_connected, const char *expected)
{
    charger_view_t v = charger_view(s, battery_full);
    char *payload = charger_view_dock_payload(s, &v, name, with_connected);

    g_assert_cmpstr(payload, ==, expected);
    g_free(payload);
}

/*
 * The payloads, to the letter. The signal carries no "connected"; the reply
 * to chargerStatusQuery does.
 */
static void test_payload(void)
{
    nyx_charger_status_t none = make(0, 0, false);
    nyx_charger_status_t wall = make(NYX_CHARGER_WALL_CONNECTED, NYX_CHARGER_DIRECT_POWERED, true);
    nyx_charger_status_t pc = make(NYX_CHARGER_PC_CONNECTED, NYX_CHARGER_USB_POWERED, true);
    nyx_charger_status_t dock = make(NYX_CHARGER_INDUCTIVE_CONNECTED, NYX_CHARGER_INDUCTIVE_POWERED, true);
    nyx_charger_status_t unseated = make(NYX_CHARGER_INDUCTIVE_CONNECTED, 0, false);

    /* the report in #858, as it should have read */
    assert_payload(&wall, true, "wall", true,
        "{\"DockConnected\":false,\"DockPower\":false,\"DockSerialNo\":\"NULL\","
        "\"USBConnected\":true,\"USBName\":\"wall\",\"Charging\":true,\"Full\":true,\"connected\":true}");
    assert_payload(&wall, true, "wall", false,
        "{\"DockConnected\":false,\"DockPower\":false,\"DockSerialNo\":\"NULL\","
        "\"USBConnected\":true,\"USBName\":\"wall\",\"Charging\":true,\"Full\":true}");
    assert_payload(&pc, false, "pc", true,
        "{\"DockConnected\":false,\"DockPower\":false,\"DockSerialNo\":\"NULL\","
        "\"USBConnected\":true,\"USBName\":\"pc\",\"Charging\":true,\"Full\":false,\"connected\":true}");
    /* a full battery with nothing plugged in */
    assert_payload(&none, true, "none", true,
        "{\"DockConnected\":false,\"DockPower\":false,\"DockSerialNo\":\"NULL\","
        "\"USBConnected\":false,\"USBName\":\"none\",\"Charging\":false,\"Full\":false,\"connected\":false}");
    assert_payload(&unseated, false, "none", false,
        "{\"DockConnected\":true,\"DockPower\":false,\"DockSerialNo\":\"NULL\","
        "\"USBConnected\":false,\"USBName\":\"none\",\"Charging\":false,\"Full\":false}");

    /* the dock's serial number is passed on when there is one */
    g_strlcpy(dock.dock_serial_number, "hp-touchstone-10w", sizeof(dock.dock_serial_number));
    assert_payload(&dock, true, "none", false,
        "{\"DockConnected\":true,\"DockPower\":true,\"DockSerialNo\":\"hp-touchstone-10w\","
        "\"USBConnected\":false,\"USBName\":\"none\",\"Charging\":true,\"Full\":true}");

    /* a serial that fills the field, with no terminator, is not read past */
    {
        char expected[sizeof(dock.dock_serial_number) + 160];
        char serial[sizeof(dock.dock_serial_number) + 1];

        memset(dock.dock_serial_number, 'S', sizeof(dock.dock_serial_number));
        memset(serial, 'S', sizeof(dock.dock_serial_number));
        serial[sizeof(dock.dock_serial_number)] = '\0';
        g_snprintf(expected, sizeof(expected),
            "{\"DockConnected\":true,\"DockPower\":true,\"DockSerialNo\":\"%s\","
            "\"USBConnected\":false,\"USBName\":\"none\",\"Charging\":true,\"Full\":true}", serial);
        assert_payload(&dock, true, "none", false, expected);
    }
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/charger_eval/none", test_none);
    g_test_add_func("/charger_eval/usb-slot", test_usb_slot);
    g_test_add_func("/charger_eval/ac-slot-is-wired", test_ac_slot_is_wired);
    g_test_add_func("/charger_eval/dock", test_dock);
    g_test_add_func("/charger_eval/unclassified-supply-counts", test_unclassified_supply_counts);
    g_test_add_func("/charger_eval/differs", test_differs);
    g_test_add_func("/charger_eval/battery-full", test_battery_full);
    g_test_add_func("/charger_eval/battery-full-latches", test_battery_full_latches);
    g_test_add_func("/charger_eval/full-keeps-charging", test_full_keeps_charging);
    g_test_add_func("/charger_eval/full-on-dock-keeps-charging", test_full_on_dock_keeps_charging);
    g_test_add_func("/charger_eval/full-without-charger", test_full_without_charger);
    g_test_add_func("/charger_eval/full-on-unpowered-dock", test_full_on_unpowered_dock);
    g_test_add_func("/charger_eval/differs-on-full", test_differs_on_full);
    g_test_add_func("/charger_eval/payload", test_payload);
    return g_test_run();
}
