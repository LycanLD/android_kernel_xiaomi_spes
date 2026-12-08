// SPDX-License-Identifier: GPL-2.0
/*
 * spes IR shim: expose a LIRC-style /dev/lirc0 that accepts the pattern
 * format used by the AOSP/LineageOS IR HAL and translates it into the
 * software-modulated byte stream expected by the Xiaomi IR hardware on
 * /dev/spidev0.1.
 */

#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/lirc.h>
#include <linux/mutex.h>
#include <linux/mm.h>

#define IR_SPI_DEV "/dev/spidev0.1"
#define DEFAULT_CARRIER_KHZ 38

/* Byte offsets from the original blob's case-table base. */
static const u8 ir_state_jump[25] = {
	0x00, 0x30, 0x20, 0x28, 0x10, 0x38, 0x48, 0x2c,
	0x54, 0x18, 0x50, 0x0c, 0x14, 0x44, 0x08, 0x24,
	0x04, 0x34, 0x4c, 0x5c, 0x3c, 0x40, 0x58, 0x60,
	0x1c,
};

struct ir_step {
	u8 byte;
	u8 next;
};

/* Case table indexed by (ir_state_jump[state] / 4). */
static const struct ir_step ir_steps[25] = {
	{ 0x00, 1  }, /* case 0  */
	{ 0x00, 17 }, /* case 1  */
	{ 0xff, 15 }, /* case 2  */
	{ 0xff, 12 }, /* case 3  */
	{ 0x07, 5  }, /* case 4  */
	{ 0xf0, 13 }, /* case 5  */
	{ 0xe0, 10 }, /* case 6  */
	{ 0xff, 0  }, /* case 7  */
	{ 0xff, 3  }, /* case 8  */
	{ 0xf8, 16 }, /* case 9  */
	{ 0x80, 4  }, /* case 10 */
	{ 0x03, 8  }, /* case 11 */
	{ 0x0f, 2  }, /* case 12 */
	{ 0x7f, 18 }, /* case 13 */
	{ 0xff, 6  }, /* case 14 */
	{ 0x3f, 21 }, /* case 15 */
	{ 0xfe, 22 }, /* case 16 */
	{ 0x00, 14 }, /* case 17 */
	{ 0xc0, 7  }, /* case 18 */
	{ 0xfc, 19 }, /* case 19 */
	{ 0x01, 11 }, /* case 20 */
	{ 0xff, 9  }, /* case 21 */
	{ 0x00, 23 }, /* case 22 */
	{ 0x00, 20 }, /* case 23 */
	{ 0x1f, 24 }, /* case 24 */
};

static unsigned int ir_carrier_khz = DEFAULT_CARRIER_KHZ;
static DEFINE_MUTEX(ir_lock);

static size_t ir_build_stream(const int __user *upattern, unsigned int count,
			      u8 *out, size_t out_size)
{
	unsigned int i, state = 0;
	size_t pos = 0;

	for (i = 0; i < count; i++) {
		unsigned int us;
		unsigned long long cycles;
		unsigned int n;

		if (get_user(us, upattern + i))
			return 0;
		if (!us)
			continue;

		cycles = (unsigned long long)us * ir_carrier_khz / 1000;

		if ((i & 1) == 0) {
			unsigned long long steps = cycles * 26;
			unsigned int k;

			if (steps < 9)
				continue;
			n = (unsigned int)((steps + 8 - 16) / 8);
			while (n--) {
				const struct ir_step *s;

				k = ir_state_jump[state] / 4;
				s = &ir_steps[k];
				if (pos >= out_size)
					return pos;
				out[pos++] = s->byte;
				state = s->next;
			}
		} else {
			unsigned long long zeros = cycles * 25;
			unsigned int z;

			if ((unsigned long long)us * ir_carrier_khz < 1000)
				continue;
			z = zeros >= 8 ? (unsigned int)((zeros - 8 + 7) / 8) + 1 : 1;
			while (z--) {
				if (pos >= out_size)
					return pos;
				out[pos++] = 0;
			}
		}
	}

	return pos;
}

static ssize_t ir_lirc_write(struct file *file, const char __user *buf,
			     size_t count, loff_t *ppos)
{
	struct file *spi;
	loff_t pos = 0;
	u8 *stream;
	size_t len;
	unsigned int entries;
	ssize_t ret;

	if (count < sizeof(int) || count % sizeof(int))
		return -EINVAL;
	entries = count / sizeof(int);
	if (entries > 4096)
		return -EINVAL;

	stream = kvmalloc(entries * 48, GFP_KERNEL);
	if (!stream)
		return -ENOMEM;

	mutex_lock(&ir_lock);
	len = ir_build_stream((const int __user *)buf, entries, stream,
			      entries * 48);
	if (!len) {
		ret = -EINVAL;
		goto out;
	}

	spi = filp_open(IR_SPI_DEV, O_WRONLY, 0);
	if (IS_ERR(spi)) {
		ret = PTR_ERR(spi);
		goto out;
	}
	ret = kernel_write(spi, stream, len, &pos);
	filp_close(spi, NULL);
	if (ret > 0)
		ret = count;

out:
	mutex_unlock(&ir_lock);
	kvfree(stream);
	return ret;
}

static long ir_lirc_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	unsigned int val;

	switch (cmd) {
	case LIRC_SET_SEND_CARRIER:
		if (get_user(val, (unsigned int __user *)arg))
			return -EFAULT;
		if (val >= 1000 && val <= 100000)
			ir_carrier_khz = val / 1000;
		return 0;
	case _IOR('i', 0x00000012, __u32):
		if (put_user(ir_carrier_khz * 1000, (unsigned int __user *)arg))
			return -EFAULT;
		return 0;
	default:
		return -ENOTTY;
	}
}

static const struct file_operations ir_lirc_fops = {
	.owner = THIS_MODULE,
	.write = ir_lirc_write,
	.unlocked_ioctl = ir_lirc_ioctl,
	.llseek = noop_llseek,
};

static struct miscdevice ir_lirc_misc = {
	.minor = MISC_DYNAMIC_MINOR,
	.name = "lirc0",
	.fops = &ir_lirc_fops,
	.mode = 0666,
};

static int __init ir_lirc_init(void)
{
	return misc_register(&ir_lirc_misc);
}

static void __exit ir_lirc_exit(void)
{
	misc_deregister(&ir_lirc_misc);
}

module_init(ir_lirc_init);
module_exit(ir_lirc_exit);

MODULE_DESCRIPTION("spes LIRC-to-spidev IR shim");
MODULE_LICENSE("GPL v2");
