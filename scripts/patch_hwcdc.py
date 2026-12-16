"""Build the ESP32 core's USB console driver with a fix for lost and late output.

The console on the ESP32-S3's own USB socket (HWCDC.cpp) failed on about half of
all short replies. Printed text waits in a queue. An interrupt, on one CPU core,
copies it into the USB hardware's 64-byte buffer; Serial.print(), on the other
core, queues text and then tells the hardware "send what you have". Two faults:

- Lost text: when "send" comes in the middle of a copy, the hardware refuses the
  rest of it, and the driver does not notice. Those characters are gone.
- Late text: with nothing in the buffer, that "send" makes an empty packet, whose
  only purpose is to set off the interrupt. Sometimes it does not, and the text
  stays in the queue until something else is printed.

Here one function, tx_pump(), does the copy and the "send" as a single step under
a lock. The interrupt calls it, and so does print(), which therefore no longer
depends on the interrupt to get started.

The framework is shared by every PlatformIO project on the computer, so it is not
edited. A corrected copy is written to the build folder and compiled instead.
Each piece of text replaced below must occur exactly as often as stated. If a new
framework version changes the file, the build stops here: check whether the bug
has been fixed upstream, and drop or adapt this script.

PlatformIO invokes this file as a pre-build script for the ESP32 environments.
"""
from __future__ import annotations

from pathlib import Path

Import("env")  # noqa: F821 - injected by PlatformIO/SCons

PUMP = """static SemaphoreHandle_t tx_lock = NULL;
// scripts/patch_hwcdc.py: one side at a time may touch the hardware's buffer.
static portMUX_TYPE tx_fifo_mux = portMUX_INITIALIZER_UNLOCKED;

// Moves up to 64 queued bytes into the buffer and sends them. Does nothing while
// the host has not picked up the previous ones; the interrupt follows when it has.
static size_t tx_pump(BaseType_t *woken) {
  size_t size = 0;
  portENTER_CRITICAL_SAFE(&tx_fifo_mux);
  if (tx_ring_buf != NULL && usb_serial_jtag_ll_txfifo_writable() == 1) {
    uint8_t *data = (uint8_t *)xRingbufferReceiveUpToFromISR(tx_ring_buf, &size, 64);
    if (data != NULL) {
      usb_serial_jtag_ll_write_txfifo(data, size);
      usb_serial_jtag_ll_txfifo_flush();
      vRingbufferReturnItemFromISR(tx_ring_buf, data, woken);
    } else {
      size = 0;
    }
  }
  portEXIT_CRITICAL_SAFE(&tx_fifo_mux);
  return size;
}

static void tx_start() {
  BaseType_t woken = pdFALSE;
  tx_pump(&woken);
  if (woken == pdTRUE && !xPortInIsrContext()) {
    portYIELD();
  }
}
"""

# The interrupt's send routine, from this line up to the next one...
ISR_FROM = "    if (tx_ring_buf != NULL && usb_serial_jtag_ll_txfifo_writable() == 1) {\n"
ISR_TO = "  if (usbjtag_intr_status & USB_SERIAL_JTAG_INTR_SERIAL_OUT_RECV_PKT) {\n"
# ... becomes this. Cleared first: a pick-up during the copy must count as new.
ISR_NEW = """    usb_serial_jtag_ll_clr_intsts_mask(USB_SERIAL_JTAG_INTR_SERIAL_IN_EMPTY);
    event.tx.len = tx_pump(&xTaskWoken);
    if (event.tx.len) {
      arduino_hw_cdc_event_post(ARDUINO_HW_CDC_EVENTS, ARDUINO_HW_CDC_TX_EVENT, &event, sizeof(arduino_hw_cdc_event_data_t), &xTaskWoken);
    }
  }

"""

# (original text, replacement, how often it occurs), in this order. PUMP comes
# last because it contains the calls that the others replace.
SEND = "usb_serial_jtag_ll_txfifo_flush();"
EDITS = (
    # Looking for a host while none is connected still needs the empty packet.
    (
        f"  // this will feed CDC TX FIFO to trigger IN_EMPTY\n  {SEND}",
        "  // this will feed CDC TX FIFO to trigger IN_EMPTY\n"
        "  portENTER_CRITICAL_SAFE(&tx_fifo_mux);\n"
        "  USB_SERIAL_JTAG.ep1_conf.wr_done = 1;\n"
        "  portEXIT_CRITICAL_SAFE(&tx_fifo_mux);",
        1,
    ),
    (SEND, "tx_start();", 5),
    ("static SemaphoreHandle_t tx_lock = NULL;\n", PUMP, 1),
)


def count_or_stop(source, text, old, wanted):
    found = text.count(old)
    if found != wanted:
        raise SystemExit(
            f"[HWCDC patch] {source} is not the version this fix was written for "
            f"(expected {wanted}x, found {found}x): {old.strip()[:70]!r}. "
            "See scripts/patch_hwcdc.py."
        )


def corrected_copy(env, node):
    source = Path(node.srcnode().get_abspath())
    text = source.read_text(encoding="utf-8").replace("\r\n", "\n")

    count_or_stop(source, text, ISR_FROM, 1)
    count_or_stop(source, text, ISR_TO, 1)
    text = text[: text.index(ISR_FROM)] + ISR_NEW + text[text.index(ISR_TO) :]
    for old, new, wanted in EDITS:
        count_or_stop(source, text, old, wanted)
        text = text.replace(old, new)

    target = Path(env.subst("$BUILD_DIR")) / "patched" / "HWCDC.cpp"
    if not target.exists() or target.read_text(encoding="utf-8") != text:
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8", newline="\n")
    return env.File(str(target))


env.AddBuildMiddleware(corrected_copy, "*HWCDC.cpp")  # noqa: F821
