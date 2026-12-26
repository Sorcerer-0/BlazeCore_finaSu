## BlazeCore FinaSU - Infinix Hot 30 (X6831) only

### Fixed
- Fingerprint: the FocalTech driver now takes its reset, IRQ and power pins from the stock tran_fp device tree node (needs testing).
- Front camera not detected: added the ov8856ff sensor to the driver search list (needs testing).
- Flashlight not working: the OCP81375 driver now matches the X6831 device tree (needs testing).
- Touch not working in recovery mode: the ILITEK driver now falls back to a built-in X6831 touch firmware.
- Power-off charging: a short Power press should show the charging animation instead of booting into System (needs testing).

### How to use power-off charging
- Tap Power to see the battery animation (the screen takes about 3 seconds to wake).
- Hold Power for about 3 to 5 seconds to boot into System.
