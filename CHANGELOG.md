## BlazeCore FinaSU - Infinix Hot 30 (X6831) 

### Added
- Wi-Fi: the chip and wlan0 now stay up when Wi-Fi is switched off (keep_on), not tested on a phone.
- Wi-Fi: standard nl80211 monitor mode on wlan0 (iw, airodump-ng), compile-tested only.

### Fixed
- Fingerprint: the FocalTech driver now takes its reset, IRQ and power pins from the stock tran_fp device tree node (needs testing).
- Front camera not detected: added the ov8856ff sensor to the driver search list (needs testing).
- Flashlight not working: the OCP81375 driver now matches the X6831 device tree (needs testing).
- Touch not working in recovery mode: the ILITEK driver now falls back to a built-in X6831 touch firmware.
- Power-off charging: a short Power press should show the charging animation instead of booting into System (needs testing).
Fingerprint: added /sys/kernel/tran_fp/vendor_name so the stock HAL picks the FocalTech library (needs testing).


fix front camera 180 degree oppsite view 
 improved scrooll and touch response
