# SPDX-License-Identifier: GPL-2.0-only
# Native sysupgrade support for ZTE ZXHN F673AV9a (Slot 0: kernel + ubi).
# Rewrites Slot 0 only; u-boot, tagparam, wlan, and Stock kernel2 are read-only.

PART_NAME=firmware
REQUIRE_IMAGE_METADATA=1
CI_KERNPART="kernel"
CI_UBIPART="ubi"

f673av9a_is_factory() {
	local img="$1"
	local magic
	magic=$(hexdump -v -n 16 -e '16/1 "%02x"' "$img" 2>/dev/null)
	[ "$magic" = "999999994444444455555555aaaaaaaa" ]
}

f673av9a_check_image() {
	local img="$1"
	local banner rfs_magic total_size file_size hdr_len

	if ! f673av9a_is_factory "$img"; then
		# Allow standard OpenWrt sysupgrade.tar for UBI config-preserving upgrades
		if tar -tf "$img" 2>/dev/null | grep -q '/CONTROL$'; then
			nand_do_platform_check "$(board_name)" "$img"
			return $?
		fi
		echo "Invalid F673AV9a image format" >&2
		return 1
	fi

	hdr_len=$(hexdump -v -s 76 -n 4 -e '1/4 "%u"' "$img" 2>/dev/null)
	if [ "$hdr_len" != "320" ]; then
		echo "Invalid F673AV9a header length: $hdr_len (expected 320)" >&2
		return 1
	fi

	banner=$(dd if="$img" bs=1 skip=128 count=32 2>/dev/null | tr -d '\000')
	case "$banner" in
	*CMCC_K419*) ;;
	*)
		echo "Invalid F673AV9a banner (missing CMCC_K419): $banner" >&2
		return 1
		;;
	esac

	rfs_magic=$(hexdump -v -s 5242880 -n 4 -e '4/1 "%02x"' "$img" 2>/dev/null)
	if [ "$rfs_magic" != "55424923" ] && [ "$rfs_magic" != "68737173" ]; then
		echo "Invalid rootfs/UBI magic at 0x500000: $rfs_magic" >&2
		return 1
	fi

	total_size=$(hexdump -v -s 88 -n 4 -e '1/4 "%u"' "$img" 2>/dev/null)
	file_size=$(wc -c < "$img" 2>/dev/null || echo 0)
	if [ -z "$total_size" ] || [ "$total_size" -lt 5242880 ] || \
	   [ "$total_size" -gt 33554432 ] || [ $((total_size % 131072)) -ne 0 ] || \
	   [ "$file_size" -lt "$total_size" ]; then
		echo "Invalid F673AV9a total_size=$total_size (file_size=$file_size)" >&2
		return 1
	fi

	return 0
}

platform_check_image() {
	[ "$#" -gt 1 ] && return 1

	case "$(board_name)" in
	zte,zxhn-f673av9a)
		f673av9a_check_image "$1"
		return $?
		;;
	*)
		echo "Sysupgrade is not implemented for $(board_name)" >&2
		return 1
		;;
	esac
}

platform_do_upgrade() {
	local img="$1"
	local rfs_magic ubi_blocks ubi_mtd

	case "$(board_name)" in
	zte,zxhn-f673av9a)
		if ! f673av9a_is_factory "$img"; then
			# Standard OpenWrt UBI sysupgrade.tar (updates kernel + rootfs volume, keeps rootfs_data)
			nand_do_upgrade "$img"
			return $?
		fi

		rfs_magic=$(hexdump -v -s 5242880 -n 4 -e '4/1 "%02x"' "$img" 2>/dev/null)
		echo "f673av9a-upgrade: writing kernel (5 MiB) to mtd 'kernel'..."
		dd if="$img" bs=131072 count=40 2>/dev/null | mtd write - kernel

		if [ "$rfs_magic" = "55424923" ]; then
			ubi_mtd=$(find_mtd_part "ubi")
			[ -z "$ubi_mtd" ] && ubi_mtd=$(find_mtd_part "rootfs")
			if [ -z "$ubi_mtd" ]; then
				echo "f673av9a-upgrade: ERROR: could not find ubi/rootfs mtd partition!" >&2
				return 1
			fi
			ubi_blocks=$(( ($(wc -c < "$img") - 5242880) / 131072 ))
			echo "f673av9a-upgrade: formatting & writing UBI ($ubi_blocks x 128 KiB) to $ubi_mtd..."
			dd if="$img" bs=131072 skip=40 count="$ubi_blocks" 2>/dev/null > /tmp/ubi.img
			ubiformat "$ubi_mtd" -y -f /tmp/ubi.img
			rm -f /tmp/ubi.img
		else
			local total_size rootfs_blocks
			total_size=$(hexdump -v -s 88 -n 4 -e '1/4 "%u"' "$img")
			rootfs_blocks=$(( (total_size - 5242880) / 131072 ))
			echo "f673av9a-upgrade: erasing & writing SquashFS ($rootfs_blocks x 128 KiB) to mtd 'rootfs'..."
			dd if="$img" bs=131072 skip=40 count="$rootfs_blocks" 2>/dev/null | \
				mtd -e rootfs write - rootfs
		fi
		;;
	esac
}

platform_copy_config() {
	if [ -f "$UPGRADE_BACKUP" ]; then
		if ubinfo /dev/ubi0 2>/dev/null | grep -q "Name:[[:space:]]*rootfs_data"; then
			local mnt="/tmp/.ubi_cfg"
			mkdir -p "$mnt"
			if mount -t ubifs /dev/ubi0_1 "$mnt" 2>/dev/null; then
				cp -af "$UPGRADE_BACKUP" "$mnt/sysupgrade.tgz"
				umount "$mnt"
			fi
			rmdir "$mnt" 2>/dev/null || true
		fi
	fi
}
