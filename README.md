# VSCP ESP32 LDR node

A Level II VSCP node for the original ESP32 with at least 4 MB flash. It reads a light-dependent resistor, applies two programmable thresholds, and sends VSCP events through the native TCP/IP daemon over Wi-Fi. Thresholds, hysteresis, debounce, zone and subzone can be changed through Level II register writes and persist in NVS. ESP-IDF's second-stage bootloader manages two OTA slots and rollback.

The project builds the upstream VSCP Level II firmware core. It handles discovery, heartbeat, standard registers and addressed register requests through an ESP32 adapter. The adapter supplies the application registers and saves settings in NVS. See [upstream source and revision](main/upstream/README.md).

## Wire the sensor

Use an ESP32-WROOM-32 development board, a bare LDR, a 10 kΩ resistor and a 100 nF capacitor. GPIO numbers below refer to the ESP32 signals on the board.

| From | To |
| --- | --- |
| ESP32 3V3 | One LDR lead |
| Other LDR lead | GPIO34 (ADC1 channel 6) and one lead of both the resistor and capacitor |
| Other lead of resistor and capacitor | ESP32 GND |
| GPIO27 | One terminal of an optional normally open OTA button |
| Other OTA button terminal | ESP32 GND |

The ADC count rises with light. The 100 nF capacitor sits across the 10 kΩ resistor. Use the board's 3.3 V rail and a shared ground. GPIO34 is an input-only ADC1 pin, so the ADC remains available while Wi-Fi runs. These instructions target the original ESP32 pinout. C3 and S3 boards require a pin and target port.

The node averages eight 12-bit conversions per 100 ms sample, then rounds the result to 0–100% of the ADC count range. The result is a relative light level. Choose thresholds by measuring your own covered and illuminated sensor. A reading near either ADC rail may stop changing as the voltage approaches the converter's usable range.

## Build and flash

Use ESP-IDF 5.4.3 with the ESP32 tools installed and activated. Start the existing VSCP TCP/IP daemon, typically on port 9598. Give the node an account allowed to authenticate, use CDTA and RETR, receive discovery and register requests, and send class 20, 1024 and 1026 events. Any daemon client permitted to send a correctly addressed write event can change the registers. Keep the TCP/IP link on a trusted LAN or private tunnel because native USER/PASS and event traffic are plaintext.

```sh
. ~/esp/esp-idf/export.sh
idf.py set-target esp32
idf.py menuconfig
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

In **VSCP LDR node**, set the Wi-Fi SSID and WPA2/WPA3 passphrase, daemon IPv4 hostname or address, daemon port and VSCP credentials. These are build-time settings. Use a private local sdkconfig, and treat configured application binaries as containing credentials. The firmware maintains one native link connection, issues SEND/CDTA/RETR commands, and reconnects after interruption. The node GUID appears in the serial log and is derived from the ESP32 station MAC.

In a Level II configuration session in VSCP Works+ connected to the same daemon, select the node by its GUID and load `mdf/ldr.xml`. Use the MDF registers or the named remote variables to change thresholds, hysteresis, debounce, zone and subzone. Read the registers back after writing. Use the Python block-write example below when multiple settings must change together to stay valid. For discovery by MDF URL, publish the file and supply its URL in menuconfig. The standard register field has 32 ASCII bytes, so use a short URL. An empty field supports manual MDF loading.

## Program the levels

| Level II address | Access | Default | Meaning |
| --- | --- | --- | --- |
| 0x00 | RW | 25 | Dark asserts when the ADC percentage is at or below this value |
| 0x01 | RW | 75 | Bright asserts when the ADC percentage is at or above this value |
| 0x02 | RW | 5 | Hysteresis in percentage points |
| 0x03 | RW | 3 | Consecutive samples, 1–50, for either assertion or clearing |
| 0x04 | RW | 0 | Zone |
| 0x05 | RW | 0 | Subzone |
| 0x10 | RO | — | Latest successful ADC percentage |
| 0x11–0x12 | RO | — | Latest successful 12-bit averaged count, MSB first |
| 0x13 | RO | — | Bit 0 dark, bit 1 bright, bit 2 latest sample valid |

Dark clears at or above low + hysteresis. Bright clears at or below high − hysteresis. The firmware requires high ≤ 100, hysteresis ≥ 1 and low + 2 × hysteresis ≤ high. Use a single block write to change interdependent values together. The node validates the entire block, commits it to NVS, and returns the effective bytes. Compare the reply with the bytes requested to detect a rejected write. If bit 2 of 0x13 is clear, the reported percentage and raw count are stale or have yet to be sampled.

Run the included Python 3 tool from the project directory. Replace the GUID below with the one from your serial log. The tool prompts for a password unless `VSCP_PASSWORD` is set.

```sh
export VSCP_USER=operator
GUID=FF:FF:FF:FF:FF:FF:FF:FE:24:6F:28:01:02:03:00:00
python3 tools/vscp-register.py --host vscp.lan --guid "$GUID" read 0x10 4
python3 tools/vscp-register.py --host vscp.lan --guid "$GUID" write 0x00 30 80 5 3 12 2
python3 tools/vscp-register.py --host vscp.lan --guid "$GUID" read 0x00 6
python3 tools/vscp-register.py --host vscp.lan --guid "$GUID" read 0xFFFFFFD0 16
```

## Events and wire format

| Class / Type | Direction | Payload |
| --- | --- | --- |
| 20 / 3 | Out | Condition on. `index, zone, subzone`. Index 0 is dark and 1 is bright |
| 20 / 4 | Out | Condition off. Same three bytes |
| 1026 / 2 | Out | Level II heartbeat with the name `ESP32 LDR`, on connection and every 30 s |
| 0 / 31 | In | Discovery broadcast with no data, FF, or FF FF |
| 1024 / 32 | Out | Discovery response with 16-byte GUID and 32-byte MDF URL field |
| 1024 / 1 | In | Read, with target GUID, four-byte address and two-byte count |
| 1024 / 2 | In | Write, with target GUID, four-byte address and one or more data bytes |
| 1024 / 3 | Out | Reply, with four-byte address and bytes read or effective write readback |

For the example configuration above, reaching the dark threshold sends event 20/3 with decimal data `0,12,2`. Leaving it sends 20/4 with those same bytes. Once a sample is valid, the node sends a snapshot of both conditions on connection and after a zone/subzone change. Consumers should treat the condition events as state updates and use the latest event for a given node and index. Samples continue while the link is down. While connected, the node queues up to 32 condition updates in order. If the queue fills, it drops the backlog, keeps the newest state and increments the error counter. The node republishes current state after reconnecting, so short excursions during an outage can be lost. Zone/subzone changes publish under the new address. Remove any retained automation state tied to the old address when migrating.

Register addresses and counts are big-endian. The destination GUID goes in the request payload. The reply uses the node GUID in the event header. Reads support 1–508 register bytes, and writes accept wire payloads of up to 492 register bytes. Supported writable ranges are the application settings, standard user ID, error counter and the restore command. Reserved reads return zero. Unaddressed and malformed requests are ignored. Direct register events and the Level I paging mechanism are outside this node's register interface.

| Standard address | Meaning |
| --- | --- |
| 0xFFFF0000–0xFFFF0001 | Max VSCP data size, `02 00` |
| 0xFFFFFF80 | ADC failure alarm in bit 0, cleared on read |
| 0xFFFFFF81–0xFFFFFF82 | Level II version reported by the upstream firmware core |
| 0xFFFFFF83 | Saturating error counter, writable |
| 0xFFFFFF84–0xFFFFFF88 | Five persistent user ID bytes |
| 0xFFFFFF94–0xFFFFFF96 | Application major, minor and patch |
| 0xFFFFFF97 | 0xF0 for this project's HTTPS OTA method when configured, otherwise 0xFF |
| 0xFFFFFFA2 | Separate writes of 0x55 then 0xAA within one second restore default thresholds/settings and clear user ID |
| 0xFFFFFFD0–0xFFFFFFDF | Node GUID |
| 0xFFFFFFE0–0xFFFFFFFF | MDF URL, zero-padded if shorter than 32 bytes |

## OTA update and recovery

1. Set **HTTPS URL of application binary** before the initial USB flash. Use a server with a certificate trusted by the ESP-IDF bundle. Set **SNTP hostname** to a reachable time server. A blank HTTPS URL leaves OTA disabled.
2. When upgrading an existing 1.0.0 node, use this 1.1.0 release with the same deployment settings and signing policy. The partition table, GUID derivation and NVS settings layout are compatible with 1.0.0. For subsequent releases, keep the deployment settings and signing policy. If building a later release, increase `version.txt` to a higher `major.minor.patch` version (each part 0–255). If releasing a corresponding MDF, update its version as well. Run `idf.py build`.
3. Upload only `build/vscp_esp32_ldr.bin` to that fixed URL. The direct HTTPS response must return HTTP 200 with a Content-Length, with no redirects and no compression. Use a dedicated update path protected from unauthorized uploads.
4. Hold the GPIO27 button and reset the ESP32. Release it once the monitor shows `OTA requested at boot`. The update task waits up to 30 seconds each for Wi-Fi and SNTP. It rejects images from another project, older or equal versions, incomplete transfers and images that fail ESP-IDF validation.
5. The updater writes the inactive slot and boots it only after verification. The new image validates NVS and starts the configured Wi-Fi driver, then checks for three consecutive successful ADC samples before confirming the image. This checks ADC API health. Test the LDR wiring and actual light range at commissioning. A failed self-test or reset before confirmation allows the bootloader to return to the previous bootable image.
6. Read `0xFFFFFF94` for three bytes to confirm the new version and read `0x00` for six bytes to confirm settings survived. If both OTA images are unusable, recover by USB with `idf.py -p /dev/ttyUSB0 flash`. This writes the initial OTA selection and image. The normal USB flash preserves the NVS partition.

The default development build trusts HTTPS server authentication for image delivery. For deployment, enable **Security features → Require signed app images** and **Verify app signature on update** in menuconfig before the first flash. Keep the same signing scheme and key across builds. Generate the corresponding ESP-IDF signing key (ECDSA version 1 for the usual original ESP32 configuration), store it privately, and sign every release. For ECDSA version 1, run `espsecure.py generate_signing_key --version 1 secure_boot_signing_key.pem` once, then set the key path under **Security features**. This mode verifies the OTA image in ESP-IDF without enabling hardware secure boot. Refer to the ESP-IDF Security guides for secure boot and flash encryption if physical access is a concern.

## Verify the installation

Run `./tests/run-host.sh` for threshold logic, MDF checks and wire tests against a mock daemon. After flashing, use a second client account (or a second connection if allowed) to monitor events.

| Check | Expected result |
| --- | --- |
| Cover and uncover the LDR while observing 0x10 | Reading decreases in darkness and increases in light |
| Cross both configured thresholds and then return to the middle | One assertion and one clearing per condition, after debounce |
| Oscillate within the hysteresis band | Active condition stays asserted |
| Write an invalid threshold block, then read 0x00–0x05 | Old settings returned and preserved |
| Reboot, or disconnect the daemon and reconnect it | Settings persist, heartbeat and condition snapshot return |
| Try a newer OTA image, then try the same version again | Newer version boots and a repeat of that version is rejected |
| Interrupt OTA download on a spare node | Existing image still boots |
| In a bench-only higher-version test build, force the initial health check false | Bootloader returns to the previous image |

If discovery works but registers time out, check the target GUID in the request data and daemon filters in both directions. If the threshold never fires, check the live percent and sample-valid bit before changing the threshold. For OTA TLS errors, check clock synchronization, server hostname and the server's certificate chain.

## References

- [VSCP Level II protocol events](https://github.com/grodansparadis/vscp-doc-spec/blob/master/class2.protocol.md)
- [VSCP register abstraction model](https://github.com/grodansparadis/vscp-doc-spec/blob/master/vscp_register_abstraction_model.md)
- [Native TCP/IP link protocol](https://github.com/grodansparadis/vscp-doc-spec/blob/master/vscp_tcpiplink.md)
- [VSCP MDF format](https://github.com/grodansparadis/vscp-doc-spec/blob/master/vscp_module_description_file.md)
- [ESP-IDF OTA, rollback and signature verification](https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32/api-reference/system/ota.html)
- [ESP-IDF ADC oneshot driver](https://docs.espressif.com/projects/esp-idf/en/v5.4/esp32/api-reference/peripherals/adc_oneshot.html)
