# Kernel crash log

When Linux crashes, its pstore driver for RAM (ramoops) saves the end of the
kernel log to a region of memory that OpenABL keeps for it. After the restart
OpenABL keeps a copy, and *Kernel crash log* appears in the menu's
*Developer options* to show it. Linux still finds the crash in
`/sys/fs/pstore` when it next boots.

## What the kernel needs

1. The options in `openabl-crash-log.config`:

   ```bash
   scripts/kconfig/merge_config.sh .config openabl-crash-log.config
   ```

   `CONFIG_PSTORE_RAM` can be a module, but then crashes before it loads
   aren't saved.

2. A warm reset after a panic. arm64 resets cold by default, which can lose
   what is in memory. Either apply
   `0002-pstore-ram-reboot-warm-after-a-panic.patch`, or add this to the
   kernel command line:

   ```
   reboot=panic_warm
   ```

3. A restart after a panic, which `CONFIG_PANIC_TIMEOUT` sets. `panic=10` on
   the command line does the same. Without it the device hangs after a panic,
   and holding the power button to get out of that can lose the log.

The devicetree needs no change: OpenABL adds the region to it.

An oops that doesn't panic is saved too, but a normal `reboot` after it is
cold. To restart on every oops, add `oops=panic` to the command line.

## Try it

This crashes the running system at once, so save your work first:

```bash
sync
echo 1 | sudo tee /proc/sys/kernel/sysrq
echo c | sudo tee /proc/sysrq-trigger
```

Open the menu on the restart, then *Developer options* and *Kernel crash
log*. *Developer options* is hidden until *Bootloader* in *Device info* is
selected seven times.

If it isn't there:

- `dmesg | grep -i -e ramoops -e pstore` in Linux should say `ramoops: using
  0x80000@0x...`. If it doesn't, the driver is missing or the devicetree has
  no region.
- *Log* in the menu, or `fastboot oem log`, has lines that start with
  `crash-log:`. They give the region's address, whether it held a crash, and
  whether the region was added to the devicetree.
- `region @0x..., no crash` after a crash also says how many zones Linux set
  up. With `4 of 4` the memory kept its contents, so Linux saved nothing.
  With `0 of 4` the memory lost its contents in the reset, or Linux's driver
  didn't start; `dmesg` tells which.

In Linux, the files are `/sys/fs/pstore/dmesg-ramoops-*`. systemd-pstore
moves them to `/var/lib/systemd/pstore` at boot. OpenABL's copy isn't
affected.

## The region

OpenABL uses 640 KiB at the top of the memory XBL reserves for loading
Android's kernel (`Kernel` in the UEFI's configuration), clear of the SoC's
carveouts and the display. The rest of that memory still goes to Linux.

| Offset | Size | Use |
|---|---|---|
| `0x00000` | 4 x 128 KiB | Linux's records, one for each crash |
| `0x80000` | 128 KiB | OpenABL's copy of the last crash; Linux isn't told about it |

The devicetree gets this node, where `BASE` is the region's address:

```dts
reserved-memory {
	ramoops@BASE {
		compatible = "ramoops";
		reg = <0x0 BASE 0x0 0x80000>;
		record-size = <0x20000>;
		no-map;
	};
};
```

Linux takes only one ramoops region, so any that the devicetree has in
`/reserved-memory` itself is disabled. If the devicetree reserves the same
memory for something else, OpenABL leaves it alone and adds nothing.

## Limits

- The log is kept in memory only. Turning the device off loses it, and so can
  a cold reset. OpenABL's copy otherwise stays until the next crash.
- Booting Android can overwrite it.
- The region is added to a devicetree that OpenABL installs, from the *Device
  model* setting or a boot entry, or that a loader passes to OpenABL's
  `EFI_DT_FIXUP_PROTOCOL`, as systemd-boot does. With *Firmware default* and
  no other devicetree, or a devicetree that the kernel or its loader brings
  without calling the protocol, there is no crash log.
- Compressed records can be read from Linux 6.6 or later. Older kernels can
  use other compression; turn it off there with `CONFIG_PSTORE_COMPRESS=n`.
- One record holds the end of the log, not all of it, and the viewer shows
  its last 400 lines. `/sys/fs/pstore` has the whole record.
- If XBL has no such memory region, or it isn't laid out as expected, OpenABL
  turns the feature off and says so in the log.
