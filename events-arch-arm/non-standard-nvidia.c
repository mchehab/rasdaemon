// SPDX-License-Identifier: GPL-2.0-only

/*
 * Copyright (c) 2026, NVIDIA CORPORATION & AFFILIATES.  All rights reserved.
 */

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "core/ras-logger.h"
#include "core/modules.h"
#include "db/ras-db.h"
#include "events-arch-arm/non-standard-nvidia.h"
#include "events-arch-arm/ras-non-standard-handler.h"

static void nvidia_format_timestamp(char *timestamp, size_t len)
{
	time_t now;
	struct tm *tm;

	if (!timestamp || !len)
		return;

	now = time(NULL);
	tm = localtime(&now);
	if (tm)
		strftime(timestamp, len, "%Y-%m-%d %H:%M:%S %z", tm);
	else
		snprintf(timestamp, len, "unknown");
}

static const char * const nvidia_reg_names[] = {
	[NVIDIA_FIELD_SIGNATURE]      = "Signature:",
	[NVIDIA_FIELD_ERROR_TYPE]     = "Error Type:",
	[NVIDIA_FIELD_ERROR_INSTANCE] = "Error Instance:",
	[NVIDIA_FIELD_SEVERITY]       = "Severity:",
	[NVIDIA_FIELD_SOCKET]         = "Socket:",
	[NVIDIA_FIELD_NUMBER_REGS]    = "Number of Registers:",
	[NVIDIA_FIELD_INSTANCE_BASE]  = "Instance Base:",
	[NVIDIA_FIELD_REG_DATA]       = "Register Data:",
};

static void decode_nvidia_cper_sec(struct ras_ns_ev_decoder *ev_decoder,
				   struct trace_seq *s,
				   const struct nvidia_cper_sec *err,
				   uint32_t len)
{
	uint32_t i, reg_data_len;
	const struct nvidia_reg_pair *regs;

	trace_seq_printf(s, "%s %.*s\n",
			 nvidia_reg_names[NVIDIA_FIELD_SIGNATURE],
			 (int)sizeof(err->signature), err->signature);
	trace_seq_printf(s, "%s %u\n",
			 nvidia_reg_names[NVIDIA_FIELD_ERROR_TYPE],
			 err->error_type);
	trace_seq_printf(s, "%s %u\n",
			 nvidia_reg_names[NVIDIA_FIELD_ERROR_INSTANCE],
			 err->error_instance);
	trace_seq_printf(s, "%s %u\n",
			 nvidia_reg_names[NVIDIA_FIELD_SEVERITY],
			 err->severity);
	trace_seq_printf(s, "%s %u\n",
			 nvidia_reg_names[NVIDIA_FIELD_SOCKET],
			 err->socket);
	trace_seq_printf(s, "%s %u\n",
			 nvidia_reg_names[NVIDIA_FIELD_NUMBER_REGS],
			 err->number_regs);
	trace_seq_printf(s, "%s 0x%llx\n",
			 nvidia_reg_names[NVIDIA_FIELD_INSTANCE_BASE],
			 (unsigned long long)err->instance_base);

	/* Calculate register data length */
	reg_data_len = len - sizeof(struct nvidia_cper_sec);

	if (err->number_regs > 0) {
		uint32_t expected_size = err->number_regs * sizeof(struct nvidia_reg_pair);

		trace_seq_printf(s, "%s %u bytes (%u register pairs)\n",
				 nvidia_reg_names[NVIDIA_FIELD_REG_DATA],
				 reg_data_len, err->number_regs);

		if (reg_data_len >= expected_size) {
			regs = (const struct nvidia_reg_pair *)((const char *)err + sizeof(struct nvidia_cper_sec));

			/* Print all register pairs */
			for (i = 0; i < err->number_regs; i++) {
				trace_seq_printf(s, "  Reg[%u]: addr=0x%llx val=0x%llx\n",
						 i,
						 (unsigned long long)regs[i].address,
						 (unsigned long long)regs[i].value);
			}
		} else {
			trace_seq_printf(s, "  WARNING: Data truncated (expected %u bytes)\n",
					 expected_size);
		}
	}
}

#define NVIDIA_VERA_VERSION 1
#define NVIDIA_VERA_CPU_INFO_MAJOR 0

static uint16_t nvidia_vera_le16(const void *p)
{
	uint16_t v;

	memcpy(&v, p, sizeof(v));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	v = __builtin_bswap16(v);
#endif
	return v;
}

static uint32_t nvidia_vera_le32(const void *p)
{
	uint32_t v;

	memcpy(&v, p, sizeof(v));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	v = __builtin_bswap32(v);
#endif
	return v;
}

static uint64_t nvidia_vera_le64(const void *p)
{
	uint64_t v;

	memcpy(&v, p, sizeof(v));
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	v = __builtin_bswap64(v);
#endif
	return v;
}

struct nvidia_vera_event_sec {
	uint8_t version;
	uint8_t event_context_count;
	uint8_t source_device_type;
	uint8_t reserved;
	uint16_t event_type;
	uint16_t event_sub_type;
	uint64_t event_link_id;
	char source_module_signature[16];
} __attribute__((packed));

struct nvidia_vera_cpu_info {
	uint16_t info_version;
	uint8_t info_size;
	uint8_t socket_number;
	uint32_t architecture;
	uint8_t chip_serial_number[16];
	uint64_t instance_base;
} __attribute__((packed));

struct nvidia_vera_context_sec {
	uint32_t context_size;
	uint16_t context_version;
	uint16_t reserved;
	uint16_t data_format_type;
	uint16_t data_format_version;
	uint32_t data_size;
} __attribute__((packed));

struct nvidia_vera_context {
	uint32_t context_size;
	uint16_t context_version;
	uint16_t data_format_type;
	uint16_t data_format_version;
	uint32_t data_size;
	const uint8_t *data;
};

struct nvidia_vera_decoded {
	char signature[17];
	uint8_t version;
	uint8_t event_context_count;
	uint8_t source_device_type;
	uint16_t event_type;
	uint16_t event_sub_type;
	uint64_t event_link_id;
	uint8_t socket;
	uint32_t architecture;
	uint8_t chip_serial_number[16];
	uint64_t instance_base;
	size_t context_offset;
	bool pcie;
};

static void nvidia_trace_hex_bytes(struct trace_seq *s, const uint8_t *buf, size_t len)
{
	size_t i;

	for (i = 0; i < len; i++)
		trace_seq_printf(s, "%02x", buf[i]);
}

static int nvidia_vera_context_entry_count(const struct nvidia_vera_context *ctx)
{
	if (!ctx)
		return -EINVAL;
	if (ctx->data_size > INT_MAX)
		return -EOVERFLOW;

	switch (ctx->data_format_type) {
	case 0:
		return 0;
	case 1:
		return ctx->data_size / 16;
	case 2:
	case 3:
		return ctx->data_size / 8;
	case 4:
		return ctx->data_size / 4;
	default:
		return -EINVAL;
	}
}

static int nvidia_vera_context_u64_pair(const struct nvidia_vera_context *ctx,
					unsigned int index, uint64_t *addr, uint64_t *val)
{
	int count;

	if (!ctx || !addr || !val || ctx->data_format_type != 1)
		return -EINVAL;

	count = nvidia_vera_context_entry_count(ctx);
	if (count < 0)
		return count;
	if (index >= (unsigned int)count)
		return -ERANGE;

	*addr = nvidia_vera_le64(ctx->data + index * 16);
	*val = nvidia_vera_le64(ctx->data + index * 16 + 8);

	return 0;
}

static int nvidia_vera_context_u32_pair(const struct nvidia_vera_context *ctx,
					unsigned int index, uint32_t *addr, uint32_t *val)
{
	int count;

	if (!ctx || !addr || !val || ctx->data_format_type != 2)
		return -EINVAL;

	count = nvidia_vera_context_entry_count(ctx);
	if (count < 0)
		return count;
	if (index >= (unsigned int)count)
		return -ERANGE;

	*addr = nvidia_vera_le32(ctx->data + index * 8);
	*val = nvidia_vera_le32(ctx->data + index * 8 + 4);

	return 0;
}

static int nvidia_vera_context_u64_value(const struct nvidia_vera_context *ctx,
					 unsigned int index, uint64_t *val)
{
	int count;

	if (!ctx || !val || ctx->data_format_type != 3)
		return -EINVAL;

	count = nvidia_vera_context_entry_count(ctx);
	if (count < 0)
		return count;
	if (index >= (unsigned int)count)
		return -ERANGE;

	*val = nvidia_vera_le64(ctx->data + index * 8);

	return 0;
}

static int nvidia_vera_context_u32_value(const struct nvidia_vera_context *ctx,
					 unsigned int index, uint32_t *val)
{
	int count;

	if (!ctx || !val || ctx->data_format_type != 4)
		return -EINVAL;

	count = nvidia_vera_context_entry_count(ctx);
	if (count < 0)
		return count;
	if (index >= (unsigned int)count)
		return -ERANGE;

	*val = nvidia_vera_le32(ctx->data + index * 4);

	return 0;
}

static int nvidia_vera_validate_context_data(uint16_t data_format_type,
					     uint32_t data_size)
{
	switch (data_format_type) {
	case 0:
		return 0;
	case 1:
		return data_size % 16 ? -EINVAL : 0;
	case 2:
	case 3:
		return data_size % 8 ? -EINVAL : 0;
	case 4:
		return data_size % 4 ? -EINVAL : 0;
	default:
		return -EOPNOTSUPP;
	}
}

static void nvidia_vera_print_context(struct trace_seq *s,
				      const struct nvidia_vera_context *ctx,
				      unsigned int index, bool pcie)
{
	struct nvidia_vera_context registers;
	int entries;
	unsigned int i;
	uint64_t addr64, val64;
	uint32_t addr32, val32;
	int rc;

	trace_seq_printf(s,
			 "context[%u]: version=%u format=%u format_version=%u context_size=%u data_size=%u\n",
			 index, ctx->context_version, ctx->data_format_type,
			 ctx->data_format_version, ctx->context_size,
			 ctx->data_size);

	if (ctx->data_format_type == 0 && ctx->data_size > 0) {
		unsigned int prefix_len = ctx->data_size > 16 ? 16 : ctx->data_size;

		trace_seq_printf(s, "context[%u]_opaque_prefix: ", index);
		nvidia_trace_hex_bytes(s, ctx->data, prefix_len);
		trace_seq_printf(s, "\n");

		/* PCIe RASv2 has nine register pairs before its validity mask and metadata. */
		if (!pcie || ctx->context_version || ctx->data_format_version ||
		    ctx->context_size != sizeof(struct nvidia_vera_context_sec) ||
		    ctx->data_size != 560)
			return;

		registers = *ctx;
		registers.data_format_type = 1;
		registers.data_size = 9 * 16;
		ctx = &registers;
	}

	entries = nvidia_vera_context_entry_count(ctx);
	if (entries < 0) {
		trace_seq_printf(s, "  WARNING: invalid context data (%d)\n", entries);
		return;
	}

	trace_seq_printf(s, "context[%u]_entries: %d\n", index, entries);

	for (i = 0; i < (unsigned int)entries; i++) {
		switch (ctx->data_format_type) {
		case 1:
			rc = nvidia_vera_context_u64_pair(ctx, i, &addr64, &val64);
			if (!rc)
				trace_seq_printf(s, "  context[%u].reg[%u]: addr=0x%016llx val=0x%016llx\n",
						 index, i,
						 (unsigned long long)addr64,
						 (unsigned long long)val64);
			break;
		case 2:
			rc = nvidia_vera_context_u32_pair(ctx, i, &addr32, &val32);
			if (!rc)
				trace_seq_printf(s, "  context[%u].reg[%u]: addr=0x%08x val=0x%08x\n",
						 index, i, addr32, val32);
			break;
		case 3:
			rc = nvidia_vera_context_u64_value(ctx, i, &val64);
			if (!rc)
				trace_seq_printf(s, "  context[%u].value[%u]: 0x%016llx\n",
						 index, i, (unsigned long long)val64);
			break;
		case 4:
			rc = nvidia_vera_context_u32_value(ctx, i, &val32);
			if (!rc)
				trace_seq_printf(s, "  context[%u].value[%u]: 0x%08x\n",
						 index, i, val32);
			break;
		default:
			break;
		}
	}
}

static int nvidia_decode_vera_header(const void *buf, size_t len,
				     struct nvidia_vera_decoded *decoded)
{
	static const char pcie_signature[16] = "PCIe";
	const struct nvidia_vera_event_sec *event = buf;
	const struct nvidia_vera_cpu_info *cpu_info;
	const uint8_t *bytes = buf;
	size_t offset;

	if (!buf || !decoded)
		return -EINVAL;
	if (len < sizeof(*event))
		return -ENODATA;
	if (event->version != NVIDIA_VERA_VERSION)
		return -EOPNOTSUPP;
	if (event->source_device_type != 0)
		return -EOPNOTSUPP;

	offset = sizeof(*event);
	if (len - offset < sizeof(*cpu_info))
		return -ENODATA;

	cpu_info = (const void *)(bytes + offset);
	if ((nvidia_vera_le16(&cpu_info->info_version) >> 8) != NVIDIA_VERA_CPU_INFO_MAJOR)
		return -EOPNOTSUPP;
	if (cpu_info->info_size < sizeof(*cpu_info))
		return -EINVAL;
	if (len - offset < cpu_info->info_size)
		return -ENODATA;

	memset(decoded, 0, sizeof(*decoded));
	memcpy(decoded->signature, event->source_module_signature,
	       sizeof(event->source_module_signature));
	decoded->signature[sizeof(event->source_module_signature)] = '\0';
	decoded->version = event->version;
	decoded->event_context_count = event->event_context_count;
	decoded->source_device_type = event->source_device_type;
	decoded->event_type = nvidia_vera_le16(&event->event_type);
	decoded->event_sub_type = nvidia_vera_le16(&event->event_sub_type);
	decoded->event_link_id = nvidia_vera_le64(&event->event_link_id);
	decoded->socket = cpu_info->socket_number;
	decoded->architecture = nvidia_vera_le32(&cpu_info->architecture);
	memcpy(decoded->chip_serial_number, cpu_info->chip_serial_number,
	       sizeof(cpu_info->chip_serial_number));
	decoded->instance_base = nvidia_vera_le64(&cpu_info->instance_base);
	decoded->context_offset = offset + cpu_info->info_size;
	decoded->pcie = len == 640 && event->event_context_count == 1 &&
			!nvidia_vera_le16(&cpu_info->info_version) &&
			cpu_info->info_size == sizeof(*cpu_info) &&
			!memcmp(event->source_module_signature, pcie_signature,
				sizeof(pcie_signature));
	return 0;
}

static int nvidia_decode_vera_context(const uint8_t *bytes, size_t len,
				      size_t *offset, struct nvidia_vera_context *ctx)
{
	const struct nvidia_vera_context_sec *wire;
	size_t remaining = len - *offset;
	size_t advance;
	int ret;

	if (remaining < sizeof(*wire))
		return -ENODATA;

	wire = (const void *)(bytes + *offset);
	ctx->context_size = nvidia_vera_le32(&wire->context_size);
	ctx->data_format_type = nvidia_vera_le16(&wire->data_format_type);
	ctx->data_size = nvidia_vera_le32(&wire->data_size);

	if (ctx->context_size < sizeof(*wire) || ctx->context_size % 16)
		return -EINVAL;

	ret = nvidia_vera_validate_context_data(ctx->data_format_type, ctx->data_size);
	if (ret)
		return ret;

	if (ctx->data_size > remaining - sizeof(*wire))
		return -ENODATA;

	/* Only legacy opaque contexts exclude the data from the size. */
	advance = ctx->context_size;
	if (!ctx->data_format_type && advance == sizeof(*wire))
		advance += ctx->data_size;
	else if (ctx->data_size > advance - sizeof(*wire))
		return -EINVAL;
	if (advance > remaining)
		return -ENODATA;

	ctx->context_version = nvidia_vera_le16(&wire->context_version);
	ctx->data_format_version = nvidia_vera_le16(&wire->data_format_version);
	ctx->data = bytes + *offset + sizeof(*wire);
	*offset += advance;
	return 0;
}

static const struct db_fields nvidia_ns_fields[] = {
	{ .name = "id",			.type = DB_TYPE_SERIAL, .is_pk = true },
	{ .name = "timestamp",		.type = DB_TYPE_TIMESTAMP},
	{ .name = "signature",		.type = DB_TYPE_TEXT },
	{ .name = "error_type",		.type = DB_TYPE_INT32 },
	{ .name = "error_instance",	.type = DB_TYPE_INT32 },
	{ .name = "severity",		.type = DB_TYPE_INT32 },
	{ .name = "socket",		.type = DB_TYPE_INT32 },
	{ .name = "number_regs",	.type = DB_TYPE_INT32 },
	{ .name = "instance_base",	.type = DB_TYPE_INT64 },
	{ .name = "reg_data",		.type = DB_TYPE_BLOB },
	{ .name = "raw_data",		.type = DB_TYPE_BLOB },
};

static const struct db_table_descriptor nvidia_ns_table = {
	.name = "nvidia_ns_event",
	.fields = nvidia_ns_fields,
	.num_fields = ARRAY_SIZE(nvidia_ns_fields),
};

static struct db_desc_and_stmt nvidia_ns_db = {
	.desc = &nvidia_ns_table,
};

static int nvidia_ns_decode(struct ras_events *ras,
			    struct ras_ns_ev_decoder *ev_decoder,
			    struct trace_seq *s,
			    struct ras_non_standard_event *event)
{
	const struct nvidia_cper_sec *err;
	uint32_t reg_data_len;
	char timestamp[64];
	int pos = 1;

	if (event->length < sizeof(struct nvidia_cper_sec)) {
		trace_seq_printf(s, "NVIDIA CPER section too small: %u bytes\n",
				 event->length);
		return -1;
	}

	err = (const struct nvidia_cper_sec *)event->error;

	nvidia_format_timestamp(timestamp, sizeof(timestamp));

	decode_nvidia_cper_sec(ev_decoder, s, err, event->length);
	WARN_ONCE(ras->record_events && !nvidia_ns_db.stmt, ALL, LOG_WARNING,
		  "Can't insert into table %s: no statement\n",
		  nvidia_ns_db.desc->name);

	reg_data_len = event->length - sizeof(struct nvidia_cper_sec);

	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++, (uint64_t)timestamp,
		-1);
	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++,
		(uint64_t)err->signature, sizeof(err->signature));
	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++, err->error_type,
		-1);
	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++, err->error_instance,
		-1);
	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++, err->severity, -1);
	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++, err->socket, -1);
	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++, err->number_regs,
		-1);
	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++, err->instance_base,
		-1);

	if (reg_data_len > 0) {
		const uint8_t *reg_data =
		    (const uint8_t *)err + sizeof(struct nvidia_cper_sec);

		db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++,
			(uint64_t)reg_data, reg_data_len);
	} else {
		db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++,
			(uint64_t)NULL, -1);
	}

	db_bind(&nvidia_ns_table, nvidia_ns_db.stmt, pos++,
		(uint64_t)event->error, event->length);
	db_eval_stmt(nvidia_ns_db.stmt, "NVIDIA");

	return 0;
}

static const struct db_fields nvidia_vera_ns_fields[] = {
	{ .name = "id",				.type = DB_TYPE_SERIAL, .is_pk = true },
	{ .name = "timestamp",			.type = DB_TYPE_TIMESTAMP},
	{ .name = "signature",			.type = DB_TYPE_TEXT },
	{ .name = "event_type",			.type = DB_TYPE_INT32 },
	{ .name = "event_sub_type",		.type = DB_TYPE_INT32 },
	{ .name = "event_link_id",		.type = DB_TYPE_INT64 },
	{ .name = "source_device_type",		.type = DB_TYPE_INT32 },
	{ .name = "event_context_count",	.type = DB_TYPE_INT32 },
	{ .name = "socket",			.type = DB_TYPE_INT32 },
	{ .name = "architecture",		.type = DB_TYPE_INT64 },
	{ .name = "chip_serial_number",		.type = DB_TYPE_BLOB },
	{ .name = "instance_base",		.type = DB_TYPE_INT64 },
	{ .name = "raw_data",			.type = DB_TYPE_BLOB },
};

static const struct db_table_descriptor nvidia_vera_ns_table = {
	.name = "nvidia_vera_ns_event",
	.fields = nvidia_vera_ns_fields,
	.num_fields = ARRAY_SIZE(nvidia_vera_ns_fields),
};

static struct db_desc_and_stmt nvidia_vera_ns_db = {
	.desc = &nvidia_vera_ns_table,
};

static struct db_desc_and_stmt * const nvidia_tables[] = {
	&nvidia_ns_db,
	&nvidia_vera_ns_db,
};

static int nvidia_vera_ns_decode(struct ras_events *ras,
				 struct ras_ns_ev_decoder *ev_decoder,
				 struct trace_seq *s,
				 struct ras_non_standard_event *event)
{
	struct nvidia_vera_decoded decoded;
	struct nvidia_vera_context ctx;
	char timestamp[64];
	int rc, pos = 1;
	unsigned int i;

	rc = nvidia_decode_vera_header(event->error, event->length, &decoded);
	if (rc)
		goto invalid;

	nvidia_format_timestamp(timestamp, sizeof(timestamp));

	trace_seq_printf(s, "NVIDIA Vera CPER section, error_data_length: %u\n",
			 event->length);
	trace_seq_printf(s, "version: %u\n", decoded.version);
	trace_seq_printf(s, "signature: %s\n", decoded.signature);
	trace_seq_printf(s, "event_type: %u\n", decoded.event_type);
	trace_seq_printf(s, "event_sub_type: %u\n", decoded.event_sub_type);
	trace_seq_printf(s, "event_link_id: 0x%016llx\n",
			 (unsigned long long)decoded.event_link_id);
	trace_seq_printf(s, "source_device_type: %u\n",
			 decoded.source_device_type);
	trace_seq_printf(s, "socket: %u\n", decoded.socket);
	trace_seq_printf(s, "architecture: 0x%x\n", decoded.architecture);
	trace_seq_printf(s, "chip_serial_number: ");
	nvidia_trace_hex_bytes(s, decoded.chip_serial_number,
			       sizeof(decoded.chip_serial_number));
	trace_seq_printf(s, "\n");
	trace_seq_printf(s, "instance_base: 0x%016llx\n",
			 (unsigned long long)decoded.instance_base);
	trace_seq_printf(s, "event_context_count: %u\n",
			 decoded.event_context_count);

	for (i = 0; i < decoded.event_context_count; i++) {
		rc = nvidia_decode_vera_context(event->error, event->length,
						&decoded.context_offset, &ctx);
		if (rc) {
			trace_seq_printf(s, "context[%u]: ", i);
			goto invalid;
		}
		nvidia_vera_print_context(s, &ctx, i, decoded.pcie);
	}

	WARN_ONCE(ras->record_events && !nvidia_vera_ns_db.stmt, ALL,
		  LOG_WARNING, "Can't insert into table %s: no statement\n",
		  nvidia_vera_ns_db.desc->name);

	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)timestamp, -1);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.signature, sizeof(decoded.signature) - 1);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.event_type, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.event_sub_type, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.event_link_id, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.source_device_type, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.event_context_count, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.socket, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.architecture, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.chip_serial_number,
		sizeof(decoded.chip_serial_number));
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)decoded.instance_base, 4);
	db_bind(&nvidia_vera_ns_table, nvidia_vera_ns_db.stmt, pos++,
		(uint64_t)event->error, event->length);

	db_eval_stmt(nvidia_vera_ns_db.stmt, "NVIDIA Vera");

	return 0;

invalid:
	trace_seq_printf(s, "%s NVIDIA Vera CPER section, error_data_length: %u, ret: %d\n",
			 rc == -EOPNOTSUPP ? "Unsupported" : "Malformed",
			 event->length, rc);
	return -1;
}

static struct ras_ns_ev_decoder nvidia_ns_ev_decoder = {
	.sec_type = NVIDIA_GRACE_SEC_TYPE_UUID,
	.decode = nvidia_ns_decode,
};

static struct ras_ns_ev_decoder nvidia_vera_ns_ev_decoder = {
	.sec_type = NVIDIA_VERA_SEC_TYPE_UUID,
	.decode = nvidia_vera_ns_decode,
};

static int nvidia_init(struct ras_module_ctx *ctx)
{
	size_t i;
	int rc;

	for (i = 0; i < ARRAY_SIZE(nvidia_tables); i++) {
		rc = ras_db_table_register(ctx, nvidia_tables[i]);
		if (rc) {
			ras_db_table_unregister(ctx);
			return rc;
		}
	}

	rc = register_ns_ev_decoder(&nvidia_ns_ev_decoder);
	if (rc) {
		ras_db_table_unregister(ctx);
		return rc;
	}

	rc = register_ns_ev_decoder(&nvidia_vera_ns_ev_decoder);
	if (rc) {
		unregister_ns_ev_decoder(&nvidia_ns_ev_decoder);
		ras_db_table_unregister(ctx);
	}

	return rc;
}

static void nvidia_cleanup(struct ras_module_ctx *ctx)
{
	unregister_ns_ev_decoder(&nvidia_vera_ns_ev_decoder);
	unregister_ns_ev_decoder(&nvidia_ns_ev_decoder);
	ras_db_table_unregister(ctx);
}

static const struct ras_module_entry nvidia_module = {
	.name = "non-standard-nvidia",
	.level = SUB_EVENT_MODULE,
	.init = nvidia_init,
	.cleanup = nvidia_cleanup,
};

REGISTER_RAS_MODULE(nvidia_module);
