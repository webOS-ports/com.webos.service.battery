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

/**
 * @file charger_eval.h
 *
 * One evaluation of a nyx charger status that every signal and reply is
 * derived from, so that they cannot disagree with each other.
 *
 * USBDockStatus.USBConnected used to be (powered & USB_POWERED), while
 * chargerStatus.connected and chargerConnected.connected were (connected
 * != 0). nyx fills "powered" with USB_POWERED only for the supply in its USB
 * slot and with DIRECT_POWERED for the one in its AC slot; on a Qualcomm
 * smb2/smb5 part those two slots are the two halves of the same USB input
 * (pc_port for an SDP source, usb for everything else), so a wall charger
 * reported USBConnected:false to the display manager and connected:true to
 * sleepd at the same time, and an unplug seen by one half and not the other
 * produced a disconnect on one signal and nothing on the other.
 *
 * "Charging" and "Full" are two answers, not one. "Charging" is "a charger
 * is delivering power", which is what nyx's is_charging says and what three
 * readers take it to mean: the display manager counts an inductive dock as
 * connected only while DockConnected and Charging are both set, systemui
 * reads a connected supply that is not Charging as one too weak to charge
 * from and warns about it, and the shell works out a full battery for itself
 * on top of a Charging that stays set. Clearing it at 100%, as this service
 * did for a while to stop the shell showing a full battery as charging, made
 * systemui raise "Device May Not Charge" on a full battery
 * (webOS-ports/meta-webos-ports#858) and told the display manager the dock
 * had gone. So Charging stays set for as long as the charger is there, and
 * "Full" says separately that the battery on it has stopped taking charge.
 *
 * Header-only and free of luna-service so it can be unit-tested on a host.
 */

#ifndef _CHARGER_EVAL_H_
#define _CHARGER_EVAL_H_

#include <stdbool.h>
#include <glib.h>
#include <nyx/common/nyx_charger_common.h>

/** The most a battery at 100% may still be taking, in mA, to count as full. */
#define CHARGER_BATTERY_FULL_MAX_MA 50

/**
 * Whether a battery reading is that of a full battery.
 *
 * Decided from the readings, not from the driver's status: Samsung's
 * sec_battery never reports "Full" on a USB cable (an SM-T520 at 100%, 4.33 V
 * and 0 mA says "Discharging"). Full is 100% with no more than
 * CHARGER_BATTERY_FULL_MAX_MA going in, instantaneous and averaged; a
 * positive current is one into the battery, which nyx's battery module
 * normalises.
 *
 * Once full it stays full until the level drops below 100% or the battery
 * goes away (was_full), so a top-off current that tapers through the
 * threshold, or comes back for a moment, does not flip the answer with
 * every reading and broadcast each flip.
 */
static inline bool
charger_battery_full(bool present, int percentage, int current_mA,
                     int avg_current_mA, bool was_full)
{
    if (!present || percentage < 100)
        return false;

    if (was_full)
        return true;

    return current_mA <= CHARGER_BATTERY_FULL_MAX_MA &&
           avg_current_mA <= CHARGER_BATTERY_FULL_MAX_MA;
}

typedef struct
{
    bool wired;     /**< a charger on a cable: USB, wall-via-USB, or mains */
    bool dock;      /**< an inductive dock */
    bool any;       /**< anything at all that counts as a charger */
    bool charging;  /**< a charger is delivering power (nyx's is_charging) */
    bool full;      /**< a charger is connected and the battery on it is full */
} charger_view_t;

/**
 * @param s             what nyx's charger module reported
 * @param battery_full  charger_battery_full() of the last battery reading
 */
static inline charger_view_t
charger_view(const nyx_charger_status_t *s, bool battery_full)
{
    charger_view_t v;

    v.wired = (s->connected & (NYX_CHARGER_PC_CONNECTED |
                               NYX_CHARGER_WALL_CONNECTED |
                               NYX_CHARGER_DIRECT_CONNECTED)) != 0 ||
              (s->powered & (NYX_CHARGER_USB_POWERED |
                             NYX_CHARGER_DIRECT_POWERED)) != 0;

    v.dock = (s->connected & NYX_CHARGER_INDUCTIVE_CONNECTED) != 0 ||
             (s->powered & NYX_CHARGER_INDUCTIVE_POWERED) != 0;

    /*
     * A supply nyx could not classify (only "online" on a Touch or Wireless
     * node) sets neither flag but does set is_charging; it is still a
     * charger as far as sleepd's veto is concerned.
     */
    v.any = v.wired || v.dock || s->connected != 0 || s->powered != 0 ||
            s->is_charging;

    v.charging = s->is_charging;

    /*
     * Only ever said of a battery on a charger: off one, a battery at 100%
     * is just a battery, and reporting it would make a level that drops to
     * 99% on battery look like a charger change to broadcast.
     */
    v.full = battery_full && v.any;

    return v;
}

static inline bool
charger_view_differs(const charger_view_t *a, const charger_view_t *b)
{
    return a->wired != b->wired || a->dock != b->dock ||
           a->any != b->any || a->charging != b->charging ||
           a->full != b->full;
}

/** The "type" of chargerStatus: what the display manager keys off. */
static inline const char *
charger_view_type(const charger_view_t *v)
{
    if (v->dock)
        return "inductive";
    if (v->wired)
        return "usb";
    return "none";
}

/**
 * The payload of the USBDockStatus signal and, with_connected, of the
 * chargerStatusQuery reply. usb_name is nyx's name for what is on the cable
 * ("pc", "wall", "direct" or "none"). To be freed with g_free().
 *
 * "connected" is only in the reply: sleepd reads it there, and the signal
 * keeps to the fields its readers have always been sent.
 */
static inline char *
charger_view_dock_payload(const nyx_charger_status_t *s, const charger_view_t *v,
                          const char *usb_name, bool with_connected)
{
    /* Bounded by the field: nyx does not promise the terminator. */
    int serial_max = (int) sizeof(s->dock_serial_number);

    return g_strdup_printf("{\"DockConnected\":%s,\"DockPower\":%s,\"DockSerialNo\":\"%.*s\","
                "\"USBConnected\":%s,\"USBName\":\"%s\",\"Charging\":%s,\"Full\":%s%s%s}",
                v->dock ? "true" : "false",
                (s->powered & NYX_CHARGER_INDUCTIVE_POWERED) ? "true" : "false",
                serial_max, s->dock_serial_number[0] ? s->dock_serial_number : "NULL",
                v->wired ? "true" : "false",
                usb_name,
                v->charging ? "true" : "false",
                v->full ? "true" : "false",
                with_connected ? ",\"connected\":" : "",
                with_connected ? (v->any ? "true" : "false") : "");
}

#endif /* _CHARGER_EVAL_H_ */
