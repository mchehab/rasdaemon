// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2026 Mauro Carvalho Chehab <mchehab+huawei@kernel.org>
 *
 * Test several events.
 */

#include "config.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "core/modules.h"
#include "core/ras-events.h"
#include "core/ras-logger.h"
#include "db/ras-db-backend.h"
#include "db/ras-db.h"
#include "events-arch-arm/non-standard-ampere.h"
#include "events-arch-arm/non-standard-ampereone.h"
#include "events-arch-arm/non-standard-jaguarmicro.h"
#include "events-arch-arm/non-standard-nvidia.h"
#include "events-arch-arm/non-standard-yitian.h"
#include "events-arch-arm/ras-arm-handler.h"
#include "events-arch-arm/ras-arm-vendor-data.h"
#include "events-arch-arm/ras-non-standard-handler.h"
#include "events-arch-riscv/ras-reri-handler.h"
#include "events-arch-x86/ras-erst.h"
#include "events-arch-x86/ras-mce-handler.h"
#include "events/ras-aer-handler.h"
#include "events/ras-cxl-handler.h"
#include "events/ras-devlink-handler.h"
#include "events/ras-diskerror-handler.h"
#include "events/ras-extlog-handler.h"
#include "events/ras-mc-handler.h"
#include "events/ras-memory-failure-handler.h"
#include "events/ras-pcie-link-handler.h"
#include "events/ras-signal-handler.h"
#include "actions/ras-cpu-isolation.h"
#include "actions/ras-page-isolation.h"
#include "actions/ras-poison-page-stat.h"
#include "actions/abrt-report.h"
#include "actions/ipmi-bmc.h"
#include "actions/ras-pcie-edpc.h"
#include "tests/trace-mock.h"
#include "tests/unittest.h"

#define RUN_FEATURE_GROUP(group_name, test_array) \
	_cmocka_run_group_tests(group_name, test_array, ARRAY_SIZE(test_array), \
				NULL, NULL)
#define RUN_EVENT(group, event, ...) \
	ras_event_test_handler(group, event)(__VA_ARGS__)

#define DISKERROR_TRACE_EVENT "block_rq_error"

static void init_trace(struct trace_seq *seq, struct tep_record *record,
		       struct ras_events *ras)
{
	memset(record, 0, sizeof(*record));
	memset(ras, 0, sizeof(*ras));
	record->ts = 100;
	ras->use_uptime = true;
	user_hz = 100;
	trace_seq_init(seq);
	trace_mock_start();
}

static const char *finish_trace(struct trace_seq *seq)
{
	trace_seq_terminate(seq);
	trace_mock_stop();
	return seq->buffer ? seq->buffer : "";
}

#ifdef HAVE_NON_STANDARD
static bool decoder_is_registered(const char *type)
{
	for (size_t i = 0; i < ras_ns_test_decoder_count(); i++) {
		const char *candidate = ras_ns_test_decoder_type(i);

		if (candidate && !strcmp(candidate, type))
			return true;
	}
	return false;
}

static void test_non_standard_decoder_registry(void **state)
{
	struct ras_ns_ev_decoder decoder = {
		.sec_type = "00000000-0000-0000-0000-000000000001",
	};
	struct ras_ns_ev_decoder duplicate_type = {
		.sec_type = decoder.sec_type,
	};
	size_t count = ras_ns_test_decoder_count();

	assert_int_equal(register_ns_ev_decoder(NULL), -EINVAL);
	assert_int_equal(register_ns_ev_decoder(&decoder), 0);
	assert_int_equal(ras_ns_test_decoder_count(), count + 1);
	assert_int_equal(register_ns_ev_decoder(&decoder), -EEXIST);
	assert_int_equal(register_ns_ev_decoder(&duplicate_type), -EEXIST);
	unregister_ns_ev_decoder(&decoder);
	assert_int_equal(ras_ns_test_decoder_count(), count);
	assert_int_equal(register_ns_ev_decoder(&decoder), 0);
	assert_int_equal(ras_ns_test_decoder_count(), count + 1);
	unregister_ns_ev_decoder(&decoder);
	assert_int_equal(ras_ns_test_decoder_count(), count);
}

static void test_uuid_formatting(void **state)
{
	const unsigned char uuid_le[16] = {
		0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66,
		0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	};
	const unsigned char uuid_be[16] = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	};

	assert_string_equal(ras_uuid_str((const char *)uuid_le, RAS_UUID_LE),
			    "00112233-4455-6677-8899-aabbccddeeff");
	assert_string_equal(ras_uuid_str((const char *)uuid_be, RAS_UUID_BE),
			    "00112233-4455-6677-8899-aabbccddeeff");
}

static const struct CMUnitTest non_standard_tests[] = {
	cmocka_unit_test(test_non_standard_decoder_registry),
	cmocka_unit_test(test_uuid_formatting),
};

static int test_non_standard(void)
{
	return RUN_FEATURE_GROUP("non-standard CPER", non_standard_tests);
}
#endif

static void test_mc_complete_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;

	modules_cleanup_type(ACTIONS_MODULE);
	init_trace(&seq, &record, &ras);
	trace_mock_add_value("error_type", HW_EVENT_ERR_CORRECTED);
	trace_mock_add_value("error_count", 2);
	trace_mock_add_raw("msg", "ECC", 4);
	trace_mock_add_raw("label", "DIMM_A0", 8);
	trace_mock_add_value("mc_index", 1);
	trace_mock_add_value("top_layer", 0);
	trace_mock_add_value("middle_layer", 1);
	trace_mock_add_value("lower_layer", 2);
	trace_mock_add_value("address", 0x12345000);
	trace_mock_add_value("grain_bits", 64);
	trace_mock_add_value("syndrome", 0xab);
	trace_mock_add_raw("driver_detail",
			   "APEI location node:0 card:0 module:0 rank:0 device:0 bank:1 row:2",
			   72);
	assert_int_equal(RUN_EVENT("ras", "mc_event", &seq, &record, &event,
				   &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "2 Corrected errors: ECC on DIMM_A0"));
	assert_non_null(strstr(output, "location: 0:1:2"));
	assert_non_null(strstr(output, "address: 0x12345000"));
	trace_seq_destroy(&seq);
}

static void test_mc_missing_field_is_reported(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;

	ras_logger_clean();
	init_trace(&seq, &record, &ras);
	assert_int_equal(RUN_EVENT("ras", "mc_event", &seq, &record, &event,
				   &ras), 0);
	finish_trace(&seq);
	assert_non_null(strstr(mock_log_buf, "can't parse field #0"));
	ras_logger_clean();
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest mc_tests[] = {
	cmocka_unit_test(test_mc_complete_record),
	cmocka_unit_test(test_mc_missing_field_is_reported),
};

int test_mc(void)
{
	return RUN_FEATURE_GROUP("EDAC memory-controller events", mc_tests);
}

#ifdef HAVE_ABRT_REPORT
static void test_abrt_report_formats_mc_event(void **state)
{
	struct ras_mc_event event = {
		.error_count = 2,
		.error_type = "Corrected",
		.msg = "ECC",
		.label = "DIMM0",
		.mc_index = 1,
		.top_layer = 0,
		.middle_layer = 1,
		.lower_layer = 2,
		.address = 0x1000,
		.grain = 64,
		.syndrome = 7,
		.driver_detail = "detail",
	};
	char output[2048];
	int rc;

	strscpy(event.timestamp, "2026-08-25 00:00:00 +0000",
		sizeof(event.timestamp));
	rc = abrt_report_test_format(MC_EVENT, &event, output, sizeof(output));
	assert_int_equal(rc, 0);
	assert_non_null(strstr(output, "BACKTRACE=timestamp=2026-08-25"));
	assert_non_null(strstr(output, "error_type=Corrected"));
	assert_non_null(strstr(output, "address=4096"));
	rc = abrt_report_test_format(NR_EVENTS, &event, output, sizeof(output));
	assert_int_equal(rc, -1);
	rc = abrt_report_test_format(MC_EVENT, NULL, output, sizeof(output));
	assert_int_equal(rc, -1);
}

static void test_abrt_report_formats_extlog_event(void **state)
{
	struct ras_extlog_event event = {
		.error_seq = 9,
		.etype = 3,
		.severity = 2,
		.address = 0x12340000,
		.pa_mask_lsb = 12,
		.fru_text = "DIMM A0",
		.cper_data_length = 32,
	};
	char output[2048];
	int rc;

	strscpy(event.timestamp, "2026-08-28 00:00:00 +0000",
		sizeof(event.timestamp));
	rc = abrt_report_test_format(EXTLOG_EVENT, &event, output,
				     sizeof(output));
	assert_int_equal(rc, 0);
	assert_non_null(strstr(output, "error_sequence=9"));
	assert_non_null(strstr(output, "address=0x12340000"));
	assert_non_null(strstr(output, "fru_text=DIMM A0"));
}

static void test_abrt_report_formats_cxl_memory_sparing_event(void **state)
{
	struct ras_cxl_memory_sparing_event event = {
		.hdr.memdev = "mem0",
		.hdr.host = "host0",
		.hdr.serial = 0x1234,
		.hdr.log_type = "failure",
		.hdr.hdr_uuid = "uuid",
		.hdr.hdr_flags = 1,
		.flags = 3,
		.result = 2,
		.validity_flags = 0xff,
		.res_avail = 4,
		.channel = 1,
		.sub_channel = 2,
		.rank = 3,
		.nibble_mask = 0xa5,
		.bank_group = 4,
		.bank = 5,
		.row = 1024,
		.column = 64,
	};
	char output[4096];
	int rc;

	strscpy(event.hdr.timestamp, "2026-08-28 00:00:00 +0000",
		sizeof(event.hdr.timestamp));
	strscpy(event.hdr.hdr_timestamp, "2026-08-28 00:00:01 +0000",
		sizeof(event.hdr.hdr_timestamp));
	rc = abrt_report_test_format(CXL_MEMORY_SPARING_EVENT, &event, output,
				     sizeof(output));
	assert_int_equal(rc, 0);
	assert_non_null(strstr(output, "memdev=mem0"));
	assert_non_null(strstr(output, "resources_available=4"));
	assert_non_null(strstr(output, "nibble_mask=0xa5"));
	assert_non_null(strstr(output, "row=1024"));
}

static const struct CMUnitTest abrt_report_tests[] = {
	cmocka_unit_test(test_abrt_report_formats_mc_event),
	cmocka_unit_test(test_abrt_report_formats_extlog_event),
	cmocka_unit_test(test_abrt_report_formats_cxl_memory_sparing_event),
};

int test_abrt_report(void)
{
	return RUN_FEATURE_GROUP("ABRT report formatting", abrt_report_tests);
}
#endif

#ifdef HAVE_AER
static void test_aer_corrected_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;

	init_trace(&seq, &record, &ras);
	trace_mock_add_value("severity", HW_EVENT_AER_CORRECTED);
	trace_mock_add_raw("dev_name", "not-a-bdf", 10);
	trace_mock_add_value("status", BIT_ULL(0) | BIT_ULL(6));
	trace_mock_add_value("tlp_header_valid", 0);
	assert_int_equal(RUN_EVENT("ras", "aer_event", &seq, &record, &event,
				   &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "Receiver Error, Bad TLP"));
	assert_non_null(strstr(output, "Corrected"));
	trace_seq_destroy(&seq);
}

static void test_aer_requires_severity(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;

	init_trace(&seq, &record, &ras);
	assert_int_equal(RUN_EVENT("ras", "aer_event", &seq, &record, &event,
				   &ras), -1);
	finish_trace(&seq);
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest aer_tests[] = {
	cmocka_unit_test(test_aer_corrected_record),
	cmocka_unit_test(test_aer_requires_severity),
};

int test_aer(void)
{
	return RUN_FEATURE_GROUP("PCIe AER", aer_tests);
}
#endif

#ifdef HAVE_ARM
static int arm_vendor_data_decode_count;

static void test_arm_vendor_data_decode(struct trace_seq *s,
					const uint8_t *buf, uint32_t length)
{
	arm_vendor_data_decode_count++;
}

static void test_arm_vendor_data_registry(void **state)
{
	const struct ras_arm_vendor_data_handler handler = {
		.name = "test-arm-vendor-data",
		.midr = 0x410fd0c0,
		.decode = test_arm_vendor_data_decode,
	};
	const struct ras_arm_vendor_data_handler duplicate = {
		.name = "test-arm-vendor-data-duplicate",
		.midr = 0x410fd0c0,
		.decode = test_arm_vendor_data_decode,
	};
	const struct ras_arm_vendor_data_handler invalid = {
		.name = "test-arm-vendor-data-invalid",
		.midr = -2,
		.decode = test_arm_vendor_data_decode,
	};
	struct trace_seq seq;
	uint8_t data = 0;

	assert_int_equal(ras_arm_vendor_data_register(NULL), -EINVAL);
	assert_int_equal(ras_arm_vendor_data_register(&invalid), -EINVAL);
	assert_int_equal(ras_arm_vendor_data_register(&handler), 0);
	assert_int_equal(ras_arm_vendor_data_register(&handler), -EEXIST);
	assert_int_equal(ras_arm_vendor_data_register(&duplicate), -EEXIST);

	trace_seq_init(&seq);
	arm_vendor_data_decode_count = 0;
	assert_true(ras_arm_vendor_data_decode(handler.midr, &seq, &data,
					       sizeof(data)));
	assert_int_equal(arm_vendor_data_decode_count, 1);
	trace_seq_destroy(&seq);

	ras_arm_vendor_data_unregister(&handler);
}

static void test_arm_processor_payload(void **state)
{
	struct ras_arm_err_info info = {
		.validation_bits = BIT(0) | BIT(1) | BIT(2) | BIT(3) | BIT(4),
		.type = BIT(1),
		.multiple_error = 2,
		.flags = BIT(0),
		.error_info = BIT(0) | (1ULL << 16),
		.virt_fault_addr = 0x1000,
		.physical_fault_addr = 0x2000,
	};
	struct ras_arm_event event = {
		.pei_error = (const uint8_t *)&info,
		.pei_len = sizeof(info),
	};
	struct trace_seq seq;

	trace_seq_init(&seq);
	assert_int_equal(ras_arm_test_parse_processor(&seq, &event), 0);
	trace_seq_terminate(&seq);
	assert_int_equal(event.error_count, 3);
	assert_non_null(strstr(event.error_types, "cache error"));
	assert_non_null(strstr(seq.buffer, "virtual fault address"));
#ifdef HAVE_CPU_FAULT_ISOLATION
	assert_int_equal(ras_arm_test_count_errors(&event, GHES_SEV_CORRECTED), 3);
#endif
	event.pei_len--;
	assert_int_equal(ras_arm_test_parse_processor(&seq, &event), -1);
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest arm_tests[] = {
	cmocka_unit_test(test_arm_vendor_data_registry),
	cmocka_unit_test(test_arm_processor_payload),
};

int test_arm(void)
{
	return RUN_FEATURE_GROUP("ARM processor events", arm_tests);
}
#endif

#ifdef HAVE_CPU_FAULT_ISOLATION
static int cpu_isolation_conflict_consume(struct ras_events *ras, int event,
					  void *data)
{
	return 0;
}

static const struct ras_event_consumer cpu_isolation_conflict = {
	.name = "cpu-isolation",
	.priority = PRI_CPU_ISOLATION,
	.events = BIT_ULL(ARM_EVENT),
	.consume = cpu_isolation_conflict_consume,
};

static void test_cpu_isolation_configuration(void **state)
{
	unsigned long value;

	assert_true(module_is_registered("cpu-isolation"));
	assert_int_equal(ras_cpu_isolation_test_parse("18", false, &value), 0);
	assert_int_equal(value, 18);
	assert_int_equal(ras_cpu_isolation_test_parse("2h", true, &value), 0);
	assert_int_equal(value, 7200);
	assert_int_equal(ras_cpu_isolation_test_parse("5x", true, &value), -1);
	assert_int_equal(ras_cpu_isolation_test_parse("", false, &value), -1);
}

static void test_cpu_isolation_init_rollback(void **state)
{
	const char *current = getenv("CPU_ISOLATION_ENABLE");
	char *saved = current ? strdup(current) : NULL;
	struct ras_events ras = { 0 };

	modules_cleanup_type(ACTIONS_MODULE);
	assert_int_equal(setenv("CPU_ISOLATION_ENABLE", "yes", 1), 0);
	assert_int_equal(ras_event_consumer_register(&cpu_isolation_conflict), 0);
	assert_int_equal(module_init(&ras, "cpu-isolation"), -EEXIST);
	assert_false(module_is_enabled("cpu-isolation"));
	assert_int_equal(ras_cpu_isolation_test_cpu_count(), 0);
	assert_int_equal(ras_event_consumer_unregister(&cpu_isolation_conflict), 0);

	assert_int_equal(module_init(&ras, "cpu-isolation"), 0);
	assert_true(module_is_enabled("cpu-isolation"));
	assert_true(ras_cpu_isolation_test_cpu_count() > 0);
	assert_int_equal(module_cleanup("cpu-isolation"), 0);
	assert_int_equal(ras_cpu_isolation_test_cpu_count(), 0);

	if (saved) {
		assert_int_equal(setenv("CPU_ISOLATION_ENABLE", saved, 1), 0);
		free(saved);
	} else {
		assert_int_equal(unsetenv("CPU_ISOLATION_ENABLE"), 0);
	}
}

static const struct CMUnitTest cpu_isolation_tests[] = {
	cmocka_unit_test(test_cpu_isolation_configuration),
	cmocka_unit_test(test_cpu_isolation_init_rollback),
};

int test_cpu_isolation(void)
{
	return RUN_FEATURE_GROUP("CPU fault isolation", cpu_isolation_tests);
}
#endif

#ifdef HAVE_CXL
static void test_cxl_common_decoders(void **state)
{
	const unsigned char uuid[16] = {
		0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
		0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	};
	char timestamp[64];

	assert_string_equal(ras_cxl_test_log_type(0), "Informational");
	assert_string_equal(ras_cxl_test_log_type(3), "Fatal");
	assert_string_equal(ras_cxl_test_log_type(99), "Unknown");
	assert_string_equal(ras_cxl_test_uuid((const char *)uuid),
			    "00112233-4455-6677-8899-aabbccddeeff");
	ras_cxl_test_convert_timestamp(0, timestamp, sizeof(timestamp));
	assert_string_equal(timestamp, "1970-01-01 00:00:00 +0000");
}

static void test_cxl_poison_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;

	init_trace(&seq, &record, &ras);
	trace_mock_add_raw("memdev", "mem0", 5);
	trace_mock_add_raw("host", "host0", 6);
	trace_mock_add_value("serial", 0x1234);
	trace_mock_add_value("trace_type", 1);
	trace_mock_add_raw("region", "region0", 8);
	trace_mock_add_raw("uuid", "uuid0", 6);
	trace_mock_add_value("hpa", 0x1000);
	trace_mock_add_value("hpa_alias0", 0x2000);
	trace_mock_add_value("dpa", 0x3000);
	trace_mock_add_value("dpa_length", 0x40);
	trace_mock_add_value("source", 3);
	trace_mock_add_value("flags", 0);
	assert_int_equal(RUN_EVENT("cxl", "cxl_poison", &seq, &record,
				   &event, &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "trace_type:Inject"));
	assert_non_null(strstr(output, "source:Injected"));
	assert_non_null(strstr(output, "dpa:0x3000"));
	trace_seq_destroy(&seq);
}

static unsigned int mmer_published;
static struct {
	unsigned int event_sub_type;
	unsigned int validity_flags;
	unsigned int health_status;
	unsigned int cor_per_err_cnt;
	int device_temp;
	uint64_t serial;
	bool component;
	char memdev[16];
	char host[16];
} mmer_record;

static int capture_mmer(struct ras_events *ras, int event, void *data)
{
	const struct ras_cxl_memory_module_event *ev = data;

	mmer_record.event_sub_type = ev->event_sub_type;
	mmer_record.validity_flags = ev->validity_flags;
	mmer_record.health_status = ev->health_status;
	mmer_record.cor_per_err_cnt = ev->cor_per_err_cnt;
	mmer_record.device_temp = ev->device_temp;
	mmer_record.serial = ev->hdr.serial;
	mmer_record.component = !!ev->comp_id;
	snprintf(mmer_record.memdev, sizeof(mmer_record.memdev), "%s", ev->hdr.memdev);
	snprintf(mmer_record.host, sizeof(mmer_record.host), "%s", ev->hdr.host);
	mmer_published++;
	return 0;
}

static void test_cxl_memory_module_extensions(void **state)
{
	/* Bit 0 selects event_sub_type; bit 1 selects validity_flags. */
	static const struct {
		unsigned int present;
		unsigned int readable;
		bool health;
		bool component;
		int result;
		unsigned int validity;
	} cases[] = {
		{ 0, 0, true, false, 0 },
		{ 1, 1, true, false, 0 },
		{ 2, 2, true, true, 0, 1 },
		{ 3, 3, true, true, 0, 1 },
		{ 1, 0, true, false, -1 },
		{ 2, 0, true, false, -1 },
		{ 0, 0, false, false, -1 },
		{ 2, 2, true, false, -1, 1 },
		{ 2, 2, true, false, 0, 0 },
		{ 3, 3, true, false, 0, 0 },
		{ 0, 0, true, true, 0, 0 },
		{ 3, 3, false, true, -1, 1 },
		{ 2, 2, true, false, 0, 2 },
	};
	static const struct ras_event_consumer consumer = {
		.name = "test-cxl-memory-module",
		.priority = PRI_NORMAL,
		.events = BIT_ULL(CXL_MEMORY_MODULE_EVENT),
		.consume = capture_mmer,
	};
	static const unsigned char uuid[16] = { 1 };
	static const unsigned char component[16] = { 0xa5 };

	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		struct tep_format_field subtype = { .name = "event_sub_type" };
		struct tep_format_field validity = { .name = "validity_flags" };
		struct tep_event event = { 0 };
		struct trace_seq seq;
		struct tep_record record;
		struct ras_events ras;
		const char *output;
		int ret;

		assert_int_equal(ras_event_consumer_register(&consumer), 0);
		if (cases[i].present & 2)
			event.format.fields = &validity;
		if (cases[i].present & 1) {
			subtype.next = event.format.fields;
			event.format.fields = &subtype;
		}
		init_trace(&seq, &record, &ras);
		trace_mock_add_raw("memdev", "mem0", 5);
		trace_mock_add_raw("host", "host0", 6);
		trace_mock_add_raw("hdr_uuid", uuid, sizeof(uuid));
		trace_mock_add_value("serial", 0x1234);
		trace_mock_add_value("log", 0);
		trace_mock_add_value("hdr_flags", 0);
		trace_mock_add_value("hdr_handle", 1);
		trace_mock_add_value("hdr_related_handle", 0);
		trace_mock_add_value("hdr_timestamp", 0);
		trace_mock_add_value("hdr_length", 128);
		trace_mock_add_value("hdr_maint_op_class", 0);
		trace_mock_add_value("event_type", 3);
		if (cases[i].health)
			trace_mock_add_value("health_status", 1);
		trace_mock_add_value("media_status", 0);
		trace_mock_add_value("add_status", 0);
		trace_mock_add_value("life_used", 10);
		trace_mock_add_value("device_temp", 30);
		trace_mock_add_value("dirty_shutdown_cnt", 2);
		trace_mock_add_value("cor_vol_err_cnt", 3);
		trace_mock_add_value("cor_per_err_cnt", 4);
		if (cases[i].readable & 1)
			trace_mock_add_value("event_sub_type", 2);
		if (cases[i].readable & 2)
			trace_mock_add_value("validity_flags", cases[i].validity);
		if (cases[i].component)
			trace_mock_add_raw("comp_id", component, sizeof(component));
		mmer_published = 0;
		ret = RUN_EVENT("cxl", "cxl_memory_module", &seq,
				&record, &event, &ras);
		output = finish_trace(&seq);
		assert_int_equal(ras_event_consumer_unregister(&consumer), 0);
		assert_int_equal(ret, cases[i].result);
		assert_int_equal(mmer_published, !cases[i].result);
		if (!cases[i].result) {
			assert_int_equal(mmer_record.health_status, 1);
			assert_int_equal(mmer_record.device_temp, 30);
			assert_int_equal(mmer_record.cor_per_err_cnt, 4);
			assert_int_equal(mmer_record.event_sub_type,
					 (cases[i].present & 1) * 2);
			assert_int_equal(mmer_record.validity_flags,
					 cases[i].validity);
			assert_int_equal(mmer_record.component, !!(cases[i].validity & 1));
			if (cases[i].present & 1)
				assert_non_null(strstr(output, "event_sub_type:Unsupported Config Data"));
			else
				assert_null(strstr(output, "event_sub_type:"));
		}
		trace_seq_destroy(&seq);
	}
}

static void test_cxl_memory_module_legacy_record(void **state)
{
	/* Linux v6.6 field layout; the event ID and payload are synthetic. */
	static const char format[] =
		"name: cxl_memory_module\n"
		"ID: 100\n"
		"format:\n"
		"\tfield:unsigned short common_type; offset:0; size:2; signed:0;\n"
		"\tfield:unsigned char common_flags; offset:2; size:1; signed:0;\n"
		"\tfield:unsigned char common_preempt_count; offset:3; size:1; signed:0;\n"
		"\tfield:int common_pid; offset:4; size:4; signed:1;\n"
		"\n"
		"\tfield:__data_loc char[] memdev; offset:8; size:4; signed:0;\n"
		"\tfield:__data_loc char[] host; offset:12; size:4; signed:0;\n"
		"\tfield:int log; offset:16; size:4; signed:1;\n"
		"\tfield:uuid_t hdr_uuid; offset:20; size:16; signed:0;\n"
		"\tfield:u64 serial; offset:40; size:8; signed:0;\n"
		"\tfield:u32 hdr_flags; offset:48; size:4; signed:0;\n"
		"\tfield:u16 hdr_handle; offset:52; size:2; signed:0;\n"
		"\tfield:u16 hdr_related_handle; offset:54; size:2; signed:0;\n"
		"\tfield:u64 hdr_timestamp; offset:56; size:8; signed:0;\n"
		"\tfield:u8 hdr_length; offset:64; size:1; signed:0;\n"
		"\tfield:u8 hdr_maint_op_class; offset:65; size:1; signed:0;\n"
		"\tfield:u8 event_type; offset:66; size:1; signed:0;\n"
		"\tfield:u8 health_status; offset:67; size:1; signed:0;\n"
		"\tfield:u8 media_status; offset:68; size:1; signed:0;\n"
		"\tfield:u8 life_used; offset:69; size:1; signed:0;\n"
		"\tfield:u32 dirty_shutdown_cnt; offset:72; size:4; signed:0;\n"
		"\tfield:u32 cor_vol_err_cnt; offset:76; size:4; signed:0;\n"
		"\tfield:u32 cor_per_err_cnt; offset:80; size:4; signed:0;\n"
		"\tfield:s16 device_temp; offset:84; size:2; signed:1;\n"
		"\tfield:u8 add_status; offset:86; size:1; signed:0;\n"
		"\n"
		"print fmt: \"synthetic CXL record\"\n";
	static const struct {
		const char *name;
		unsigned long long value;
	} values[] = {
		{ "common_type", 100 },
		{ "memdev", (5U << 16) | 96 },
		{ "host", (6U << 16) | 101 },
		{ "serial", 0x1234 },
		{ "hdr_handle", 1 },
		{ "hdr_length", 128 },
		{ "event_type", 3 },
		{ "health_status", 1 },
		{ "life_used", 10 },
		{ "device_temp", 30 },
		{ "dirty_shutdown_cnt", 2 },
		{ "cor_vol_err_cnt", 3 },
		{ "cor_per_err_cnt", 4 },
	};
	static const struct ras_event_consumer consumer = {
		.name = "test-cxl-memory-module-legacy",
		.priority = PRI_NORMAL,
		.events = BIT_ULL(CXL_MEMORY_MODULE_EVENT),
		.consume = capture_mmer,
	};
	unsigned char data[128] = { 0 };
	struct tep_handle *tep;
	struct tep_event *event;
	struct trace_seq seq;
	struct tep_record record;
	struct ras_events ras;
	const char *output;
	int ret;

	tep = tep_alloc();
	assert_non_null(tep);
	tep_set_file_bigendian(tep, TEP_LITTLE_ENDIAN);
	assert_int_equal(tep_parse_event(tep, format, sizeof(format) - 1, "cxl"), 0);
	event = tep_find_event_by_name(tep, "cxl", "cxl_memory_module");
	assert_non_null(event);
	for (size_t i = 0; i < ARRAY_SIZE(values); i++) {
		struct tep_format_field *field = tep_find_any_field(event, values[i].name);

		assert_non_null(field);
		for (int j = 0; j < field->size; j++)
			data[field->offset + j] = values[i].value >> (j * 8);
	}
	memcpy(data + 96, "mem0", 5);
	memcpy(data + 101, "host0", 6);
	init_trace(&seq, &record, &ras);
	trace_mock_stop();
	record.data = data;
	record.size = sizeof(data);
	assert_int_equal(ras_event_consumer_register(&consumer), 0);
	mmer_published = 0;
	ret = RUN_EVENT("cxl", "cxl_memory_module", &seq, &record, event, &ras);
	output = finish_trace(&seq);
	assert_int_equal(ras_event_consumer_unregister(&consumer), 0);
	assert_int_equal(ret, 0);
	assert_int_equal(mmer_published, 1);
	assert_string_equal(mmer_record.memdev, "mem0");
	assert_string_equal(mmer_record.host, "host0");
	assert_int_equal(mmer_record.serial, 0x1234);
	assert_int_equal(mmer_record.health_status, 1);
	assert_int_equal(mmer_record.device_temp, 30);
	assert_int_equal(mmer_record.cor_per_err_cnt, 4);
	assert_int_equal(mmer_record.event_sub_type, 0);
	assert_int_equal(mmer_record.validity_flags, 0);
	assert_false(mmer_record.component);
	assert_null(strstr(output, "event_sub_type:"));
	assert_non_null(strstr(output, "cor_per_err_cnt:4"));
	trace_seq_destroy(&seq);
	tep_free(tep);
}

static void test_all_cxl_handlers_reject_empty_record(void **state)
{
	static const char * const events[] = {
		"cxl_poison",
		"cxl_aer_uncorrectable_error",
		"cxl_aer_correctable_error",
		"cxl_overflow",
		"cxl_generic_event",
		"cxl_general_media",
		"cxl_dram",
		"cxl_memory_module",
		"cxl_memory_sparing",
	};

	for (size_t i = 0; i < ARRAY_SIZE(events); i++) {
		struct trace_seq seq;
		struct tep_record record;
		struct tep_event event = { 0 };
		struct ras_events ras;

		init_trace(&seq, &record, &ras);
		assert_int_equal(RUN_EVENT("cxl", events[i], &seq, &record,
					   &event, &ras), -1);
		finish_trace(&seq);
		trace_seq_destroy(&seq);
	}
}

static const struct CMUnitTest cxl_tests[] = {
	cmocka_unit_test(test_cxl_common_decoders),
	cmocka_unit_test(test_cxl_poison_record),
	cmocka_unit_test(test_cxl_memory_module_extensions),
	cmocka_unit_test(test_cxl_memory_module_legacy_record),
	cmocka_unit_test(test_all_cxl_handlers_reject_empty_record),
};

int test_cxl(void)
{
	return RUN_FEATURE_GROUP("CXL events", cxl_tests);
}
#endif

#ifdef HAVE_DEVLINK
static void test_devlink_health_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;

	init_trace(&seq, &record, &ras);
	trace_mock_add_raw("bus_name", "pci", 4);
	trace_mock_add_raw("dev_name", "0000:01:00.0", 13);
	trace_mock_add_raw("driver_name", "driver", 7);
	trace_mock_add_raw("reporter_name", "fw", 3);
	trace_mock_add_raw("msg", "health failure", 15);
	assert_int_equal(RUN_EVENT("devlink", "devlink_health_report", &seq,
				   &record, &event, &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "1970"));
	trace_seq_destroy(&seq);
}

static void test_devlink_filter_and_net_timeout(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;

	init_trace(&seq, &record, &ras);
	ras.filters[DEVLINK_EVENT] = (void *)1;
	trace_mock_set_filter_result(FILTER_MATCH);
	assert_int_equal(RUN_EVENT("devlink", "devlink_health_report", &seq,
				   &record, &event, &ras), 0);
	finish_trace(&seq);
	trace_seq_destroy(&seq);

	init_trace(&seq, &record, &ras);
	trace_mock_add_raw("name", "eth0", 5);
	trace_mock_add_raw("driver", "netdrv", 7);
	trace_mock_add_value("queue_index", 3);
	assert_int_equal(RUN_EVENT("net", "net_dev_xmit_timeout", &seq,
				   &record, &event, &ras), 0);
	finish_trace(&seq);
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest devlink_tests[] = {
	cmocka_unit_test(test_devlink_health_record),
	cmocka_unit_test(test_devlink_filter_and_net_timeout),
};

int test_devlink(void)
{
	return RUN_FEATURE_GROUP("devlink health", devlink_tests);
}
#endif

#ifdef HAVE_DISKERROR
static void test_diskerror_mapping_and_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;

	assert_string_equal(ras_diskerror_test_error(-EIO), "I/O error");
	assert_string_equal(ras_diskerror_test_error(-12345),
			    "unknown block error");
	init_trace(&seq, &record, &ras);
	trace_mock_add_value("dev", MKDEV(8, 1));
	trace_mock_add_value("sector", 4096);
	trace_mock_add_value("nr_sector", 8);
	trace_mock_add_value("error", (unsigned long long)-EIO);
	trace_mock_add_raw("rwbs", "R", 2);
	trace_mock_add_raw("cmd", "read", 5);
	assert_int_equal(RUN_EVENT("block", DISKERROR_TRACE_EVENT, &seq,
				   &record, &event, &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "[ERROR]"));
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest diskerror_tests[] = {
	cmocka_unit_test(test_diskerror_mapping_and_record),
};

int test_diskerror(void)
{
	return RUN_FEATURE_GROUP("disk I/O errors", diskerror_tests);
}
#endif

#ifdef HAVE_EXTLOG
static void test_extlog_mappings(void **state)
{
	const unsigned char uuid[16] = {
		0x33, 0x22, 0x11, 0x00, 0x55, 0x44, 0x77, 0x66,
		0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff,
	};

	assert_string_equal(ras_extlog_test_error_type(2), "single-bit ECC");
	assert_string_equal(ras_extlog_test_error_type(99), "unknown-type");
	assert_string_equal(ras_extlog_test_severity(2), "corrected");
	assert_string_equal(ras_extlog_test_severity(99), "unknown-severity");
	assert_int_equal(ras_extlog_test_mask(0), ~0ULL);
	assert_int_equal(ras_extlog_test_mask(12), ~((1ULL << 12) - 1));
	assert_int_equal(ras_extlog_test_mask(0xff), ~0ULL);
	assert_int_equal(ras_extlog_test_mask((int8_t)0xff), ~0ULL);
	assert_int_equal(ras_extlog_test_mask(64), ~0ULL);
	assert_string_equal(ras_uuid_str((const char *)uuid, RAS_UUID_LE),
			    "00112233-4455-6677-8899-aabbccddeeff");
}

static const struct CMUnitTest extlog_tests[] = {
	cmocka_unit_test(test_extlog_mappings),
};

int test_extlog(void)
{
	return RUN_FEATURE_GROUP("ACPI EXTLOG", extlog_tests);
}
#endif

#ifdef HAVE_MEMORY_FAILURE
static void test_memory_failure_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;

	assert_string_equal(ras_memory_failure_test_page_type(0),
			    "reserved kernel page");
	assert_string_equal(ras_memory_failure_test_page_type(255),
			    "unknown page");
	assert_string_equal(ras_memory_failure_test_action_result(3),
			    "Recovered");
	assert_string_equal(ras_memory_failure_test_action_result(99), "unknown");
	modules_cleanup_type(ACTIONS_MODULE);
	assert_int_equal(module_init(&ras, "poison-page-stat"), 0);
	init_trace(&seq, &record, &ras);
	trace_mock_add_value("pfn", 0x123);
	trace_mock_add_value("type", 4);
	trace_mock_add_value("result", 3);
	assert_int_equal(RUN_EVENT("ras", "memory_failure_event", &seq,
				   &record, &event, &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "pfn=0x123"));
	assert_non_null(strstr(output, "page_type=huge page"));
	assert_non_null(strstr(output, "action_result=Recovered"));
	assert_int_equal(ras_poison_page_stat_test_calls(), 1);
	trace_seq_destroy(&seq);
	modules_cleanup_type(ACTIONS_MODULE);
}

static void test_memory_failure_page_type_from_format(void **state)
{
	struct tep_print_flag_sym sym[] = {
		{ .next = &sym[1], .value = (char *)"4",
		  .str = (char *)"free huge page" },
		{ .next = NULL, .value = (char *)"5",
		  .str = (char *)"get hwpoison page" },
	};
	struct tep_print_arg field = {
		.type = TEP_PRINT_FIELD, .field.name = (char *)"type",
	};
	struct tep_print_arg arg = {
		.type = TEP_PRINT_SYMBOL,
		.symbol.field = &field, .symbol.symbols = sym,
	};
	struct tep_event event = { .print_fmt.args = &arg };
	struct trace_seq seq;
	struct tep_record record;
	struct ras_events ras;
	const char *output;

	assert_string_equal(ras_memory_failure_test_page_type_fmt(&event, 4),
			    "free huge page");
	assert_string_equal(ras_memory_failure_test_page_type_fmt(&event, 5),
			    "get hwpoison page");
	assert_string_equal(ras_memory_failure_test_page_type_fmt(&event, 2),
			    "unknown page");

	modules_cleanup_type(ACTIONS_MODULE);
	assert_int_equal(module_init(&ras, "poison-page-stat"), 0);
	init_trace(&seq, &record, &ras);
	trace_mock_add_value("pfn", 0x123);
	trace_mock_add_value("type", 5);
	trace_mock_add_value("result", 0);
	assert_int_equal(RUN_EVENT("ras", "memory_failure_event", &seq,
				   &record, &event, &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "page_type=get hwpoison page"));
	trace_seq_destroy(&seq);
	modules_cleanup_type(ACTIONS_MODULE);
}

static const struct CMUnitTest memory_failure_tests[] = {
	cmocka_unit_test(test_memory_failure_record),
	cmocka_unit_test(test_memory_failure_page_type_from_format),
};

int test_memory_failure(void)
{
	return RUN_FEATURE_GROUP("memory failure", memory_failure_tests);
}
#endif

#ifdef HAVE_MEMORY_CE_PFA
static void test_page_pfa_configuration_and_accounting(void **state)
{
	struct ras_mc_event event = {
		.error_count = 1,
		.error_type = "Corrected",
		.address = 0x1234,
	};
	struct ras_events ras = { 0 };
#ifdef HAVE_CXL
	struct ras_cxl_dram_event dram = {
		.hpa = 0x3000,
		.descriptor = CXL_GMER_EVT_DESC_THRESHOLD_EVENT,
	};
#endif
	unsigned long value;
	char overflow[64];

	assert_true(module_is_registered("page-isolation"));
	unsetenv("PAGE_CE_THRESHOLD");
	assert_int_equal(ras_page_isolation_test_parse_value("50", false,
							     &value), 0);
	assert_int_equal(value, 50);
	assert_int_equal(ras_page_isolation_test_parse_value("1m", false,
							     &value), 0);
	assert_int_equal(value, 1000000);
	assert_int_equal(ras_page_isolation_test_parse_value("7", false,
							     &value), 0);
	assert_int_equal(value, 7);
	assert_int_equal(ras_page_isolation_test_parse_cycle("2", &value), 0);
	assert_int_equal(value, 2 * 60 * 60);
	assert_int_equal(ras_page_isolation_test_parse_value("12x", false,
							     &value), -EINVAL);
	assert_int_equal(value, 50);
	assert_int_equal(ras_page_isolation_test_parse_value("-1", false,
							     &value), -EINVAL);
	assert_int_equal(value, 50);
	assert_int_equal(ras_page_isolation_test_parse_value("184467440737095516160",
							     false, &value), -ERANGE);
	assert_int_equal(value, 50);
	snprintf(overflow, sizeof(overflow), "%lud", ULONG_MAX / 24 + 1);
	assert_int_equal(ras_page_isolation_test_parse_cycle(overflow, &value),
			 -ERANGE);
	assert_int_equal(value, 24 * 60 * 60);
	assert_int_equal(ras_page_isolation_test_parse_value("2k", false,
							     &value), 0);
	assert_int_equal(value, 2000);
	setenv("PAGE_CE_ACTION", "account", 1);
	setenv("PAGE_CE_THRESHOLD", "2", 1);
	setenv("PAGE_CE_REFRESH_CYCLE", "10s", 1);
	modules_cleanup_type(ACTIONS_MODULE);
	assert_int_equal(module_init(&ras, "page-isolation"), 0);
	assert_int_equal(ras_event_publish(&ras, MC_EVENT, &event), 0);
	assert_int_equal(ras_page_isolation_test_record_count(), 1);
	event.address = 0x1fff;
	assert_int_equal(ras_event_publish(&ras, MC_EVENT, &event), 0);
	assert_int_equal(ras_page_isolation_test_record_count(), 1);
#ifdef HAVE_CXL
	assert_int_equal(ras_event_publish(&ras, CXL_DRAM_EVENT, &dram), 0);
	assert_int_equal(ras_page_isolation_test_record_count(), 2);
#endif
	modules_cleanup_type(ACTIONS_MODULE);
	unsetenv("PAGE_CE_ACTION");
	unsetenv("PAGE_CE_THRESHOLD");
	unsetenv("PAGE_CE_REFRESH_CYCLE");
}

static const struct CMUnitTest memory_ce_pfa_tests[] = {
	cmocka_unit_test(test_page_pfa_configuration_and_accounting),
};

int test_memory_ce_pfa(void)
{
	return RUN_FEATURE_GROUP("memory page CE PFA", memory_ce_pfa_tests);
}
#endif

#ifdef HAVE_MEMORY_ROW_CE_PFA
static void test_row_pfa_parser_and_accounting(void **state)
{
	static const char detail[] =
		"APEI location node:0 card:1 module:2 rank:3 device:4 bank:5 row:6";
	struct ras_mc_event event = {
		.error_count = 0,
		.error_type = "Corrected",
		.driver_detail = detail,
		.address = 0x1000,
	};
	struct ras_events ras = { 0 };
	struct row_record record;
	unsigned long value;

	assert_true(module_is_registered("row-isolation"));
	assert_int_equal(ras_page_isolation_test_parse_row(detail, &record), 0);
	assert_int_equal(record.type, GHES);
	assert_int_equal(record.location_fields[APEI_ROW], 6);
	assert_int_not_equal(ras_page_isolation_test_parse_row("incomplete",
							       &record), 0);
	setenv("ROW_CE_THRESHOLD", "2k", 1);
	assert_int_equal(ras_page_isolation_test_parse_value("2k", true,
							     &value), 0);
	assert_int_equal(value, 2000);
	setenv("ROW_CE_ACTION", "account", 1);
	setenv("ROW_CE_THRESHOLD", "2", 1);
	setenv("ROW_CE_REFRESH_CYCLE", "10s", 1);
	modules_cleanup_type(ACTIONS_MODULE);
	assert_int_equal(module_init(&ras, "row-isolation"), 0);
	assert_int_equal(ras_event_publish(&ras, MC_EVENT, &event), 0);
	assert_int_equal(ras_page_isolation_test_row_record_count(), 1);
	event.address = 0x2000;
	assert_int_equal(ras_event_publish(&ras, MC_EVENT, &event), 0);
	assert_int_equal(ras_page_isolation_test_row_record_count(), 1);
	modules_cleanup_type(ACTIONS_MODULE);
	unsetenv("ROW_CE_ACTION");
	unsetenv("ROW_CE_THRESHOLD");
	unsetenv("ROW_CE_REFRESH_CYCLE");
}

static const struct CMUnitTest memory_row_ce_pfa_tests[] = {
	cmocka_unit_test(test_row_pfa_parser_and_accounting),
};

int test_memory_row_ce_pfa(void)
{
	return RUN_FEATURE_GROUP("memory row CE PFA", memory_row_ce_pfa_tests);
}
#endif

#ifdef HAVE_PCIE_LINK
static struct ras_pci_hp_event captured_pci_hp;
static struct ras_pcie_link_event captured_pcie_link;
static unsigned int captured_pcie_events;

static int capture_pcie_link(struct ras_events *ras, int event, void *data)
{
	if (event == PCI_HP_EVENT)
		captured_pci_hp = *(struct ras_pci_hp_event *)data;
	else
		captured_pcie_link = *(struct ras_pcie_link_event *)data;
	captured_pcie_events++;
	return 0;
}

static const struct ras_event_consumer pcie_link_consumer = {
	.name = "test-pcie-link",
	.priority = PRI_NORMAL,
	.events = BIT_ULL(PCI_HP_EVENT) | BIT_ULL(PCIE_LINK_EVENT),
	.consume = capture_pcie_link,
};

static int run_pci_hp(const char *port, int port_len, const char *slot,
		      int slot_len, int hp_event, const char **output,
		      struct trace_seq *seq)
{
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	int rc;

	init_trace(seq, &record, &ras);
	trace_mock_add_raw("port_name", port, port_len);
	trace_mock_add_raw("slot", slot, slot_len);
	if (hp_event != INT_MIN)
		trace_mock_add_value("event", (unsigned int)hp_event);
	rc = RUN_EVENT("pci", "pci_hp_event", seq, &record, &event, &ras);
	*output = finish_trace(seq);
	return rc;
}

static void test_pci_hp_record(void **state)
{
	char long_slot[PCIE_LINK_NAME_LEN + 16];
	char expected[PCIE_LINK_NAME_LEN + 16];
	struct trace_seq seq;
	const char *output;

	assert_int_equal(ras_event_consumer_register(&pcie_link_consumer), 0);
	captured_pcie_events = 0;

	assert_int_equal(run_pci_hp("0000:00:1c.0", 13, "4", 2, 2, &output,
				    &seq), 0);
	assert_non_null(strstr(output, "[NOTICE]"));
	assert_non_null(strstr(output,
			       "port 0000:00:1c.0, slot 4: CARD_PRESENT"));
	assert_int_equal(captured_pcie_events, 1);
	assert_string_equal(captured_pci_hp.port_name, "0000:00:1c.0");
	assert_string_equal(captured_pci_hp.slot, "4");
	assert_string_equal(captured_pci_hp.event, "CARD_PRESENT");
	trace_seq_destroy(&seq);

	/* Unknown and negative values are kept, not mapped to a known name. */
	assert_int_equal(run_pci_hp("0000:00:1c.0", 13, "4", 2, 4, &output,
				    &seq), 0);
	assert_string_equal(captured_pci_hp.event, "unknown (4)");
	trace_seq_destroy(&seq);
	assert_int_equal(run_pci_hp("0000:00:1c.0", 13, "4", 2, -1, &output,
				    &seq), 0);
	assert_string_equal(captured_pci_hp.event, "unknown (-1)");
	trace_seq_destroy(&seq);

	/* A string without its NUL stops at the field length. */
	assert_int_equal(run_pci_hp("0000:00:1c.0XYZ", 12, "4", 2, 1, &output,
				    &seq), 0);
	assert_string_equal(captured_pci_hp.port_name, "0000:00:1c.0");
	assert_string_equal(captured_pci_hp.event, "LINK_DOWN");
	trace_seq_destroy(&seq);

	/* A longer slot name is truncated to the payload buffer. */
	memset(long_slot, 's', sizeof(long_slot) - 1);
	long_slot[sizeof(long_slot) - 1] = '\0';
	assert_int_equal(run_pci_hp("0000:00:1c.0", 13, long_slot,
				    sizeof(long_slot), 0, &output, &seq), 0);
	assert_int_equal(strlen(captured_pci_hp.slot), PCIE_LINK_NAME_LEN - 1);
	snprintf(expected, sizeof(expected), "slot %s: LINK_UP",
		 captured_pci_hp.slot);
	assert_non_null(strstr(output, expected));
	trace_seq_destroy(&seq);

	/* A missing field rejects the record without publishing it. */
	captured_pcie_events = 0;
	assert_int_equal(run_pci_hp("0000:00:1c.0", 13, "4", 2, INT_MIN,
				    &output, &seq), -1);
	trace_seq_destroy(&seq);
	assert_int_equal(run_pci_hp(NULL, 0, "4", 2, 0, &output, &seq), -1);
	trace_seq_destroy(&seq);
	assert_int_equal(captured_pcie_events, 0);

	assert_int_equal(ras_event_consumer_unregister(&pcie_link_consumer), 0);
}

static int run_pcie_link(unsigned int type, unsigned int reason,
			 unsigned int cur, unsigned int max,
			 unsigned int status, bool with_status,
			 const char **output, struct trace_seq *seq)
{
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	int rc;

	init_trace(seq, &record, &ras);
	trace_mock_add_raw("port_name", "0000:00:02.0", 13);
	trace_mock_add_value("type", type);
	trace_mock_add_value("reason", reason);
	trace_mock_add_value("cur_bus_speed", cur);
	trace_mock_add_value("max_bus_speed", max);
	trace_mock_add_value("width", 4);
	trace_mock_add_value("flit_mode", 0);
	if (with_status)
		trace_mock_add_value("link_status", status);
	rc = RUN_EVENT("pci", "pcie_link_event", seq, &record, &event, &ras);
	*output = finish_trace(seq);
	return rc;
}

static void test_pcie_link_record(void **state)
{
	struct trace_seq seq;
	const char *output;

	assert_int_equal(ras_event_consumer_register(&pcie_link_consumer), 0);
	captured_pcie_events = 0;

	/* Root Port, hotplug, 2.5 GT/s on a 32 GT/s bus, DLLLA */
	assert_int_equal(run_pcie_link(4, 4, 0x14, 0x18, 0x2000, true,
				       &output, &seq), 0);
	assert_non_null(strstr(output, "[NOTICE]"));
	assert_non_null(strstr(output,
			       "port 0000:00:02.0 (Root Port): Hotplug event,"));
	assert_non_null(strstr(output,
			       " speed 2.5 GT/s (bus max 32.0 GT/s), width x4,"));
	assert_non_null(strstr(output, " flit mode 0, status DLLLA"));
	assert_int_equal(captured_pcie_events, 1);
	assert_string_equal(captured_pcie_link.port_name, "0000:00:02.0");
	assert_string_equal(captured_pcie_link.port_type, "Root Port");
	assert_string_equal(captured_pcie_link.reason, "Hotplug event");
	assert_string_equal(captured_pcie_link.cur_speed, "2.5 GT/s");
	assert_string_equal(captured_pcie_link.max_speed, "32.0 GT/s");
	assert_int_equal(captured_pcie_link.width, 4);
	assert_int_equal(captured_pcie_link.flit_mode, 0);
	assert_string_equal(captured_pcie_link.link_status, "DLLLA");
	trace_seq_destroy(&seq);

	/* Bandwidth notification on a Downstream Port, 64 GT/s, all flags */
	assert_int_equal(run_pcie_link(6, 3, 0x19, 0x19, 0xa800 | 0x4000, true,
				       &output, &seq), 0);
	assert_string_equal(captured_pcie_link.port_type, "Downstream Port");
	assert_string_equal(captured_pcie_link.reason,
			    "Bandwidth notification IRQ");
	assert_string_equal(captured_pcie_link.cur_speed, "64.0 GT/s");
	assert_string_equal(captured_pcie_link.link_status,
			    "LT|DLLLA|LBMS|LABS");
	trace_seq_destroy(&seq);

	/* Values without a name: reserved type, new reason, odd speeds */
	assert_int_equal(run_pcie_link(3, 5, 0xff, 0x1a, 0, true, &output,
				       &seq), 0);
	assert_string_equal(captured_pcie_link.port_type, "unknown (3)");
	assert_string_equal(captured_pcie_link.reason, "unknown (5)");
	assert_string_equal(captured_pcie_link.cur_speed, "unknown");
	assert_string_equal(captured_pcie_link.max_speed, "unknown (26)");
	assert_string_equal(captured_pcie_link.link_status, "");
	assert_non_null(strstr(output, "status none"));
	trace_seq_destroy(&seq);
	assert_int_equal(run_pcie_link(0xb, 0, 0x13, 0x14, 0, true, &output,
				       &seq), 0);
	assert_string_equal(captured_pcie_link.port_type, "unknown (11)");
	assert_string_equal(captured_pcie_link.reason, "Link retrain");
	assert_string_equal(captured_pcie_link.cur_speed, "unknown (19)");
	assert_string_equal(captured_pcie_link.max_speed, "2.5 GT/s");
	trace_seq_destroy(&seq);

	/* A missing field rejects the record without publishing it. */
	captured_pcie_events = 0;
	assert_int_equal(run_pcie_link(4, 4, 0x14, 0x18, 0, false, &output,
				       &seq), -1);
	trace_seq_destroy(&seq);
	assert_int_equal(captured_pcie_events, 0);

	assert_int_equal(ras_event_consumer_unregister(&pcie_link_consumer), 0);
}

static const struct CMUnitTest pcie_link_tests[] = {
	cmocka_unit_test(test_pci_hp_record),
	cmocka_unit_test(test_pcie_link_record),
};

int test_pcie_link(void)
{
	return RUN_FEATURE_GROUP("PCI hotplug and PCIe link events",
				 pcie_link_tests);
}
#endif

#ifdef HAVE_SIGNAL
static void test_signal_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;

	init_trace(&seq, &record, &ras);
	trace_mock_add_value("sig", SIGBUS);
	trace_mock_add_value("errno", 0);
	trace_mock_add_value("code", BUS_ADRERR);
	trace_mock_add_raw("comm", "worker", 7);
	trace_mock_add_value("pid", 42);
	trace_mock_add_value("group", 1);
	trace_mock_add_value("result", 0);
	assert_int_equal(RUN_EVENT("signal", "signal_generate", &seq, &record,
				   &event, &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "BUS_ADRERR"));
	assert_non_null(strstr(output, "Delivered"));
	assert_non_null(strstr(output, "non-existent address"));
	trace_seq_destroy(&seq);

	init_trace(&seq, &record, &ras);
	trace_mock_add_value("sig", SIGBUS);
	trace_mock_add_value("errno", 0);
	trace_mock_add_value("code", 99);
	trace_mock_add_raw("comm", "worker", 7);
	trace_mock_add_value("pid", 42);
	trace_mock_add_value("group", 1);
	trace_mock_add_value("result", 99);
	assert_int_equal(RUN_EVENT("signal", "signal_generate", &seq, &record,
				   &event, &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "code: Unknown"));
	assert_non_null(strstr(output, "res: Unknown"));
	assert_non_null(strstr(output, "msg: Unknown"));
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest signal_tests[] = {
	cmocka_unit_test(test_signal_record),
};

int test_signal(void)
{
	return RUN_FEATURE_GROUP("signal events", signal_tests);
}
#endif

#ifdef HAVE_RERI
static void test_reri_mappings_and_record(void **state)
{
	struct trace_seq seq;
	struct tep_record record;
	struct tep_event event = { 0 };
	struct ras_events ras;
	const char *output;
	uint64_t status = BIT_ULL(0) |
		((uint64_t)RERI_TT_EXPLICIT_READ << 8) |
		((uint64_t)RERI_AIT_SPA << 12) |
		((uint64_t)RERI_EC_CBA << 24);

	assert_string_equal(ras_reri_test_error_code(RERI_EC_CBA),
			    "Cache block data error");
	assert_string_equal(ras_reri_test_error_code(200), "Unknown error code");
	assert_string_equal(ras_reri_test_transaction(RERI_TT_EXPLICIT_READ),
			    "Explicit Read");
	assert_string_equal(ras_reri_test_address_type(RERI_AIT_SPA),
			    "Supervisor Physical Address");
	assert_string_equal(ras_reri_test_category(RERI_EC_CBA), "Cache");
	init_trace(&seq, &record, &ras);
	trace_mock_add_value("err_src_id", 7);
	trace_mock_add_value("source_type", RERI_SOURCE_TYPE_IOMMU);
	trace_mock_add_value("status", status);
	trace_mock_add_value("addr_info", 0xfeed0000);
	assert_int_equal(RUN_EVENT("ras", "reri_event", &seq, &record, &event,
				   &ras), 0);
	output = finish_trace(&seq);
	assert_non_null(strstr(output, "source: IOMMU"));
	assert_non_null(strstr(output, "error_type: Cache"));
	assert_non_null(strstr(output, "address: 0xfeed0000"));
	trace_seq_destroy(&seq);

	init_trace(&seq, &record, &ras);
	trace_mock_add_value("err_src_id", UINT16_MAX + 1ULL);
	assert_int_equal(RUN_EVENT("ras", "reri_event", &seq, &record, &event,
				   &ras), -1);
	finish_trace(&seq);
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest reri_tests[] = {
	cmocka_unit_test(test_reri_mappings_and_record),
};

int test_reri(void)
{
	return RUN_FEATURE_GROUP("RISC-V RERI", reri_tests);
}
#endif

#if defined(HAVE_BMC_GENERIC) || defined(HAVE_OPENBMC_UNIFIED_SEL)
static int bmc_sel_test_setup(void **state)
{
	modules_cleanup_type(ACTIONS_SUB_MODULE);
	modules_cleanup_type(ACTIONS_MODULE);
	unsetenv(BMC_GENERIC_ENABLE_ENV);
	unsetenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV);
	unsetenv(AMPERE_OEM_SEL_ENABLE_ENV);
	return 0;
}

static int bmc_sel_test_teardown(void **state)
{
	modules_cleanup_type(ACTIONS_SUB_MODULE);
	modules_cleanup_type(ACTIONS_MODULE);
	system_mock_stop();
	popen_mock_stop();
	access_mock_stop();
	unsetenv(BMC_GENERIC_ENABLE_ENV);
	unsetenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV);
	unsetenv(AMPERE_OEM_SEL_ENABLE_ENV);
	return 0;
}
#endif

#ifdef HAVE_OPENBMC_UNIFIED_SEL
static void test_openbmc_sel_disabled(void **state)
{
	struct ras_aer_event event = {
		.severity = HW_EVENT_AER_CORRECTED,
		.status = BIT_ULL(0),
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };

	unsetenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV);
	access_mock_start(NULL);
	popen_mock_start("Version : 1.5\n", 0);
	system_mock_start(0);
	/* With every BMC consumer off, nothing probes for a BMC */
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), 0);
	assert_int_equal(popen_mock_call_count(), 0);
	assert_int_equal(access_mock_call_count(), 0);
	assert_int_equal(system_mock_call_count(), 0);
}

static void test_openbmc_sel_no_device(void **state)
{
	struct ras_aer_event event = {
		.severity = HW_EVENT_AER_CORRECTED,
		.status = BIT_ULL(0),
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };

	assert_int_equal(setenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV, "yes", 1), 0);
	access_mock_start(NULL);
	popen_mock_start("Version : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
	assert_int_equal(access_mock_call_count(), 3);
	assert_int_equal(popen_mock_call_count(), 0);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), 0);
	assert_int_equal(system_mock_call_count(), 0);
}

static void test_openbmc_sel_invalid_probe(void **state)
{
	struct ras_aer_event event = {
		.severity = HW_EVENT_AER_CORRECTED,
		.status = BIT_ULL(0),
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };

	assert_int_equal(setenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV, "yes", 1), 0);
	access_mock_start("/dev/ipmi0");
	popen_mock_start("SEL Information\nEntries: 1\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
	assert_int_equal(access_mock_call_count(), 1);
	assert_int_equal(popen_mock_call_count(), 1);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), 0);
	assert_int_equal(system_mock_call_count(), 0);
}

static void test_openbmc_sel_probe_once(void **state)
{
	struct ras_events ras = { 0 };

	assert_int_equal(setenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV, "yes", 1), 0);
#ifdef HAVE_BMC_GENERIC
	assert_int_equal(setenv(BMC_GENERIC_ENABLE_ENV, "yes", 1), 0);
#endif
	access_mock_start("/dev/ipmi0");
	popen_mock_start("SEL Information\nVersion : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
#ifdef HAVE_BMC_GENERIC
	/* A second enabled consumer reuses the first probe */
	assert_int_equal(module_init(&ras, "bmc-generic"), 0);
#endif
	assert_int_equal(popen_mock_call_count(), 1);

	/* Cleaning up ipmi_bmc forgets the result, so the next init probes */
	modules_cleanup_type(ACTIONS_SUB_MODULE);
	modules_cleanup_type(ACTIONS_MODULE);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
	assert_int_equal(popen_mock_call_count(), 2);
}

static void test_openbmc_sel_report(void **state)
{
	struct ras_aer_event event = {
		.severity = HW_EVENT_AER_CORRECTED,
		.status = BIT_ULL(0),
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };

	assert_int_equal(setenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV, "yes", 1), 0);
	access_mock_start("/dev/ipmi0");
	popen_mock_start("SEL Information\nVersion : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
	assert_int_equal(popen_mock_call_count(), 1);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), 0);
	assert_int_equal(system_mock_call_count(), 1);
	assert_non_null(strstr(system_mock_last_command(), "0x19 0x02"));
	assert_non_null(strstr(system_mock_last_command(), "0x00"));
	event.dev_name = "invalid";
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), -1);
	event.dev_name = "0000:02:03.1";
	system_mock_start(1);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), -1);
	system_mock_start(0);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), 0);
	assert_int_equal(system_mock_call_count(), 1);
}

static void test_openbmc_sel_ipmitool_option(void **state)
{
	struct ras_aer_event event = {
		.severity = HW_EVENT_AER_CORRECTED,
		.status = BIT_ULL(0),
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };
	struct argp_child *children;
	char arg0[] = "rasdaemon", arg1[] = "-i";
	char *argv[3] = { arg0, arg1, NULL };
	struct argp argp = { 0 };
	int idx = -1;

	assert_int_equal(modules_argp_children(&children), 0);
	argp.children = children;
	assert_int_equal(argp_parse(&argp, 2, argv, ARGP_NO_EXIT, &idx, NULL), 0);
	modules_argp_children_free(children);
	assert_int_equal(idx, 2);

	/* -i takes precedence over a configuration file that says no */
	assert_int_equal(setenv(OPENBMC_UNIFIED_SEL_ENABLE_ENV, "no", 1), 0);
	access_mock_start("/dev/ipmi0");
	popen_mock_start("SEL Information\nVersion : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
	assert_int_equal(popen_mock_call_count(), 1);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), 0);
	assert_int_equal(system_mock_call_count(), 1);

	/* Cleanup clears the option, so later tests start without it */
	modules_cleanup_type(ACTIONS_SUB_MODULE);
	modules_cleanup_type(ACTIONS_MODULE);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "openbmc-unified-sel"), 0);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &event), 0);
	assert_int_equal(system_mock_call_count(), 1);
}

static const struct CMUnitTest openbmc_tests[] = {
	cmocka_unit_test_setup_teardown(test_openbmc_sel_disabled,
					bmc_sel_test_setup, bmc_sel_test_teardown),
	cmocka_unit_test_setup_teardown(test_openbmc_sel_no_device,
					bmc_sel_test_setup, bmc_sel_test_teardown),
	cmocka_unit_test_setup_teardown(test_openbmc_sel_invalid_probe,
					bmc_sel_test_setup, bmc_sel_test_teardown),
	cmocka_unit_test_setup_teardown(test_openbmc_sel_probe_once,
					bmc_sel_test_setup, bmc_sel_test_teardown),
	cmocka_unit_test_setup_teardown(test_openbmc_sel_report,
					bmc_sel_test_setup, bmc_sel_test_teardown),
	cmocka_unit_test_setup_teardown(test_openbmc_sel_ipmitool_option,
					bmc_sel_test_setup, bmc_sel_test_teardown),
};

int test_openbmc_sel(void)
{
	return RUN_FEATURE_GROUP("OpenBMC unified SEL", openbmc_tests);
}
#endif

#ifdef HAVE_BMC_GENERIC
static void test_bmc_generic_sel_disabled(void **state)
{
	struct ras_aer_event aer = {
		.severity = HW_EVENT_AER_CORRECTED,
		.status = BIT_ULL(0),
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };

	access_mock_start("/dev/ipmi0");
	popen_mock_start("Version : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "bmc-generic"), 0);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &aer), 0);
	assert_int_equal(access_mock_call_count(), 0);
	assert_int_equal(popen_mock_call_count(), 0);
	assert_int_equal(system_mock_call_count(), 0);
}

static void test_bmc_generic_sel_report(void **state)
{
	struct ras_aer_event aer = {
		.severity = HW_EVENT_AER_CORRECTED,
		.status = BIT_ULL(0),
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };
	const char *command;

	assert_int_equal(setenv(BMC_GENERIC_ENABLE_ENV, "yes", 1), 0);
	access_mock_start("/dev/ipmi0");
	popen_mock_start("Version : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "bmc-generic"), 0);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &aer), 0);
	command = system_mock_last_command();
	assert_string_equal(command,
			    "ipmitool raw 0x0a 0x44 0x00 0x00 0x02 0x00 0x00 0x00 0x00 0x01 0x00 0x04 0x13 0x00 0x6f 0xa7 0x02 0x19");

	aer.severity = HW_EVENT_AER_UNCORRECTED_NON_FATAL;
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &aer), 0);
	assert_non_null(strstr(system_mock_last_command(), "0xa8 0x02 0x19"));
	aer.severity = HW_EVENT_AER_UNCORRECTED_FATAL;
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &aer), 0);
	assert_non_null(strstr(system_mock_last_command(), "0xaa 0x02 0x19"));
	aer.status = 0;
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &aer), 0);
	assert_int_equal(system_mock_call_count(), 3);
}

static const struct CMUnitTest bmc_generic_tests[] = {
	cmocka_unit_test_setup_teardown(test_bmc_generic_sel_disabled,
					bmc_sel_test_setup, bmc_sel_test_teardown),
	cmocka_unit_test_setup_teardown(test_bmc_generic_sel_report,
					bmc_sel_test_setup, bmc_sel_test_teardown),
};

int test_bmc_generic(void)
{
	return RUN_FEATURE_GROUP("Generic BMC SEL", bmc_generic_tests);
}
#endif

#ifdef HAVE_PCIE_EDPC
static int edpc_test_setup(void **state)
{
	modules_cleanup_type(ACTIONS_MODULE);
	unsetenv(PCIE_EDPC_ENABLE);
	unsetenv("EDPC_DEVICE");
	return 0;
}

static int edpc_test_teardown(void **state)
{
	modules_cleanup_type(ACTIONS_MODULE);
	unsetenv(PCIE_EDPC_ENABLE);
	unsetenv("EDPC_DEVICE");
	return 0;
}

static void test_pcie_edpc_disabled(void **state)
{
	struct ras_events ras = { 0 };

	assert_true(module_is_registered("pcie-edpc"));
	assert_int_equal(module_init(&ras, "pcie-edpc"), 0);
	assert_true(module_is_enabled("pcie-edpc"));
}

static const struct CMUnitTest edpc_tests[] = {
	cmocka_unit_test_setup_teardown(test_pcie_edpc_disabled,
					edpc_test_setup, edpc_test_teardown),
};

int test_pcie_edpc(void)
{
	return RUN_FEATURE_GROUP("PCIe eDPC", edpc_tests);
}
#endif

#ifdef HAVE_MCE
static void test_mce_priv_cleanup(void **state)
{
	struct ras_events ras = { 0 };

	assert_int_equal(init_mce_priv(NULL), -EINVAL);
	ras.mce_priv = calloc(1, sizeof(*ras.mce_priv));
	assert_non_null(ras.mce_priv);
	ras.mce_priv->processor_flags = strdup("mce flags");
	assert_non_null(ras.mce_priv->processor_flags);

	free_mce_priv(&ras);
	assert_null(ras.mce_priv);
	free_mce_priv(&ras);
}

static void test_mce_vendor_decoders(void **state)
{
	struct mce_event event = {
		.status = MCI_STATUS_VAL,
	};
	struct mce_priv priv = { .cputype = CPU_ZHAOXIN };
	struct ras_events ras = { .mce_priv = &priv };

	decode_amd_errcode(&event);
	assert_string_equal(event.error_msg,
			    "Corrected error, no action required.");
	memset(&event, 0, sizeof(event));
	event.status = MCI_STATUS_VAL;
	assert_int_equal(parse_zhaoxin_event(&ras, &event), 0);
	assert_non_null(strstr(event.error_msg, "Corrected Error"));

	memset(&event, 0, sizeof(event));
	event.status = MCI_STATUS_VAL;
	event.bank = MCE_EXTENDED_BANK;
	priv.cputype = CPU_GENERIC;
	assert_int_equal(parse_intel_event(&ras, &event), 0);
	assert_string_equal(event.bank_name, "THERMAL EVENT");
}

static void test_amd_uncorrected_classification(void **state)
{
	static const struct {
		uint64_t status;
		uint64_t mcgstatus;
		const char *expected;
	} cases[] = {
		{
			.status = MCI_STATUS_UC | MCI_STATUS_PCC,
			.expected = "System Fatal error.",
		}, {
			.status = MCI_STATUS_UC,
			.mcgstatus = MCG_STATUS_RIPV,
			.expected = "Uncorrected, software restartable error.",
		}, {
			.status = MCI_STATUS_UC,
			.expected = "Uncorrected, software containable error.",
		}, {
			.status = MCI_STATUS_UC | MCI_STATUS_PCC,
			.mcgstatus = MCG_STATUS_RIPV,
			.expected = "System Fatal error.",
		},
	};
	struct mce_event event;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		memset(&event, 0, sizeof(event));
		event.status = cases[i].status;
		event.mcgstatus = cases[i].mcgstatus;
		decode_amd_errcode(&event);
		assert_string_equal(event.error_msg, cases[i].expected);
	}
}

static void test_amd_smca_bank_types(void **state)
{
	static const struct {
		unsigned int hwid, mcatype;
		const char *name;
		bool has_xec_desc;
	} cases[] = {
		{ 0xb0, 0x0, "Load Store Unit", true },
		{ 0x2e, 0x2, "Coherent Slave", true },
		{ 0x164, 0x0, "DACC Back-end Unit" },
		{ 0x157, 0x0, "DACC Front-end Unit" },
		{ 0x1e0, 0x0, "eDDR5 CMN Unit" },
		{ 0xff, 0x2, "MPART Unit" },
		{ 0xfd, 0x0, "MPASP Unit" },
		{ 0xfd, 0x1, "MPASP Unit" },
		{ 0xbe, 0x0, "MPDACC Unit" },
		{ 0xf9, 0x0, "MPM Unit" },
		{ 0x12, 0x0, "MPRAS Unit" },
		{ 0x1e1, 0x0, "PCIe Link Unit" },
		{ 0x5c, 0x0, "Die to Die Interconnect Unit" },
	};
	struct mce_priv priv = {
		.cputype = CPU_AMD_SMCA, .family = 0x1a, .model = 0x51,
	};
	struct mce_event event;
	char expected[sizeof(event.bank_name)];
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		memset(&event, 0, sizeof(event));
		event.bank = 7;
		event.ipid = (uint64_t)(cases[i].mcatype << 16 |
					cases[i].hwid) << 32;
		decode_smca_error(&event, &priv);
		snprintf(expected, sizeof(expected), "%s (bank=7)",
			 cases[i].name);
		assert_string_equal(event.bank_name, expected);
		/* Only the banks with a description table decode the XEC. */
		assert_int_equal(event.mcastatus_msg[0] != '\0',
				 cases[i].has_xec_desc);
	}

	memset(&event, 0, sizeof(event));
	event.ipid = (uint64_t)0x123 << 32;
	decode_smca_error(&event, &priv);
	assert_string_equal(event.bank_name, "");
	assert_string_equal(event.mcastatus_msg,
			    "Don't know how to decode this bank");
}

static const struct CMUnitTest mce_tests[] = {
	cmocka_unit_test(test_mce_priv_cleanup),
	cmocka_unit_test(test_mce_vendor_decoders),
	cmocka_unit_test(test_amd_uncorrected_classification),
	cmocka_unit_test(test_amd_smca_bank_types),
};

int test_mce(void)
{
	return RUN_FEATURE_GROUP("machine-check decoding", mce_tests);
}
#endif

#ifdef HAVE_ERST
struct test_erst_record {
	uint64_t status, misc, addr, mcgstatus, ip, tsc, time;
	uint8_t cpuvendor, inject_flags, severity, pad;
	uint32_t cpuid;
	uint8_t cs, bank, cpu, finished;
	uint32_t extcpu, socketid, apicid;
	uint64_t mcgcap, synd, ipid, ppin;
	uint32_t microcode;
};

static void test_erst_record_reader(void **state)
{
	char path[] = "/tmp/rasdaemon-erst-XXXXXX";
	struct test_erst_record input = {
		.status = 0x11,
		.addr = 0x22,
		.extcpu = 3,
		.bank = 4,
		.ipid = 0x55,
	};
	struct mce_event event = { 0 };
	int fd = mkstemp(path);

	assert_true(fd >= 0);
	assert_int_equal(write(fd, &input, sizeof(input)), sizeof(input));
	assert_int_equal(close(fd), 0);
	unsetenv(ERST_DELETE);
	assert_int_equal(ras_erst_test_read(path, &event), 0);
	assert_int_equal(event.status, input.status);
	assert_int_equal(event.addr, input.addr);
	assert_int_equal(event.cpu, input.extcpu);
	assert_int_equal(event.bank, input.bank);
	assert_int_equal(event.ipid, input.ipid);
	assert_int_equal(truncate(path, 4), 0);
	assert_int_equal(ras_erst_test_read(path, &event), -1);
	assert_int_equal(unlink(path), 0);
	assert_int_equal(ras_erst_test_read(path, &event), -1);
}

static const struct CMUnitTest erst_tests[] = {
	cmocka_unit_test(test_erst_record_reader),
};

int test_erst(void)
{
	return RUN_FEATURE_GROUP("ERST records", erst_tests);
}
#endif

static void test_db_table_registry(void **state)
{
	static const struct db_table_descriptor descriptor = {
		.name = "test-table",
	};
	struct db_desc_and_stmt entry = {
		.desc = &descriptor,
	};
	struct db_desc_and_stmt duplicate = {
		.desc = &descriptor,
	};
	struct ras_module_ctx ctx = { 0 }, other = { 0 };

	if (!modules_have_sql_backend())
		skip();

	assert_int_equal(ras_db_table_register(NULL, &entry), -EINVAL);
	assert_int_equal(ras_db_table_register(&ctx, NULL), -EINVAL);
	assert_int_equal(ras_db_table_register(&ctx, &entry), 0);
	assert_int_equal(ras_db_table_register(&ctx, &entry), -EEXIST);
	assert_int_equal(ras_db_table_register(&other, &duplicate), -EEXIST);
	ras_db_table_unregister(&ctx);
	assert_int_equal(ras_db_table_register(&ctx, &entry), 0);
	ras_db_table_unregister(&ctx);
}

static void test_database_registry_and_environment(void **state)
{
	unsetenv("RAS_TEST_DB_BOOL");
	assert_int_equal(env_or_bool("RAS_TEST_DB_BOOL", 1), 1);
	setenv("RAS_TEST_DB_BOOL", "no", 1);
	assert_false(env_or_bool("RAS_TEST_DB_BOOL", 1));
	setenv("RAS_TEST_DB_BOOL", "yes", 1);
	assert_true(env_or_bool("RAS_TEST_DB_BOOL", 0));
	setenv("RAS_TEST_DB_INT", "42", 1);
	assert_int_equal(env_or_int("RAS_TEST_DB_INT", 7), 42);
	setenv("RAS_TEST_DB_INT", "invalid", 1);
	assert_int_equal(env_or_int("RAS_TEST_DB_INT", 7), 7);
	unsetenv("RAS_TEST_DB_BOOL");
	unsetenv("RAS_TEST_DB_INT");
}

static void test_database_rejects_null_context(void **state)
{
	if (!modules_have_sql_backend())
		skip();

	assert_int_equal(db_open(NULL, 0, NULL, 0), -EINVAL);
}

static const struct CMUnitTest database_tests[] = {
	cmocka_unit_test(test_database_registry_and_environment),
	cmocka_unit_test(test_database_rejects_null_context),
	cmocka_unit_test(test_db_table_registry),
};

int test_database(void)
{
	return RUN_FEATURE_GROUP("database registry", database_tests);
}

#ifdef HAVE_AMP_NS_DECODE
static void test_ampere_decoder_registration(void **state)
{
	struct amp_payload0_type_sec payload = { .type = AMP_RAS_TYPE_CPU };
	struct ras_non_standard_event event = {
		.timestamp = "2026-08-25 00:00:00 +0000",
		.error = (const uint8_t *)&payload,
		.length = sizeof(payload),
	};
	struct ras_events ras = { 0 };
	struct trace_seq seq;

	assert_true(decoder_is_registered("e8ed898d-df16-43cc-8ecc-54f060ef157f"));
	trace_seq_init(&seq);
	assert_int_equal(ras_ns_test_decode("e8ed898d-df16-43cc-8ecc-54f060ef157f",
					    &ras, &seq, &event), 0);
	trace_seq_destroy(&seq);
	trace_seq_init(&seq);
	assert_true(ras_arm_vendor_data_decode(0x410fd0c0, &seq,
					       (const uint8_t *)&payload,
					       sizeof(payload)));
	trace_seq_destroy(&seq);
}

static void test_ampereone_decoder_registration(void **state)
{
	struct ampereone_payload5_type_sec payload = {
		.header.type = AMPEREONE_PAYLOAD_TYPE_5 << 12,
	};
	struct ras_non_standard_event event = {
		.timestamp = "2026-08-25 00:00:00 +0000",
		.error = (const uint8_t *)&payload,
		.length = sizeof(payload),
	};
	struct ras_events ras = { 0 };
	struct trace_seq seq;
	const char *type = "2826cc9f-448c-4c2b-86b6-a95394b7ef33";

	assert_true(decoder_is_registered(type));
	trace_seq_init(&seq);
	assert_int_equal(ras_ns_test_decode(type, &ras, &seq, &event), 0);
	trace_seq_destroy(&seq);
}

static void test_ampereone_vendor_data_registration(void **state)
{
	struct ampereone_payload0_type_sec payload = { 0 };
	struct trace_seq seq;

	trace_seq_init(&seq);
	assert_true(ras_arm_vendor_data_decode(0xc00fac30, &seq,
					       (const uint8_t *)&payload, sizeof(payload)));
	trace_seq_destroy(&seq);
}

static int find_ampereone_tables(const struct db_table_descriptor *desc,
				 void *data)
{
	static const char * const names[] = {
		"ampereone_payload0_event", "ampereone_payload1_event",
		"ampereone_payload2_event", "ampereone_payload3_event",
		"ampereone_payload4_event", "ampereone_payload5_event",
		"ampereone_payload6_event",
	};
	unsigned int *found = data;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		if (!strcmp(desc->name, names[i]))
			*found |= 1U << i;
	}

	return 0;
}

static void test_ampereone_database_tables(void **state)
{
	unsigned int found = 0;

	assert_int_equal(ras_db_table_test_foreach(find_ampereone_tables,
						   &found), 0);
	assert_int_equal(found, 0x7f);
}

#ifdef HAVE_AMPERE_OEM_SEL
static int ampere_oem_test_setup(void **state)
{
	modules_cleanup_type(ACTIONS_SUB_MODULE);
	modules_cleanup_type(ACTIONS_MODULE);
	unsetenv(AMPERE_OEM_SEL_ENABLE_ENV);
	return 0;
}

static int ampere_oem_test_teardown(void **state)
{
	modules_cleanup_type(ACTIONS_SUB_MODULE);
	modules_cleanup_type(ACTIONS_MODULE);
	system_mock_stop();
	popen_mock_stop();
	access_mock_stop();
	unsetenv(AMPERE_OEM_SEL_ENABLE_ENV);
	return 0;
}

static void test_ampere_oem_sel_disabled(void **state)
{
	struct ras_aer_event aer = {
		.severity = HW_EVENT_AER_CORRECTED,
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };

	access_mock_start("/dev/ipmi0");
	popen_mock_start("Version : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ampere-oem-sel"), 0);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &aer), 0);
	assert_int_equal(popen_mock_call_count(), 0);
	assert_int_equal(access_mock_call_count(), 0);
	assert_int_equal(system_mock_call_count(), 0);
}

static void test_ampere_oem_sel_report(void **state)
{
	struct ras_aer_event aer = {
		.severity = HW_EVENT_AER_CORRECTED,
		.dev_name = "0000:02:03.1",
	};
	struct ras_events ras = { 0 };
	const char *command;

	assert_int_equal(setenv(AMPERE_OEM_SEL_ENABLE_ENV, "yes", 1), 0);
	access_mock_start("/dev/ipmi0");
	popen_mock_start("Version : 1.5\n", 0);
	system_mock_start(0);
	assert_int_equal(module_init(&ras, "ipmi_bmc"), 0);
	assert_int_equal(module_init(&ras, "ampere-oem-sel"), 0);
	assert_int_equal(access_mock_call_count(), 1);
	assert_int_equal(popen_mock_call_count(), 1);
	assert_int_equal(ras_event_publish(&ras, AER_EVENT, &aer), 0);
	assert_int_equal(system_mock_call_count(), 1);
	command = system_mock_last_command();
	assert_string_equal(command,
			    "ipmitool raw 0x0a 0x44 0x00 0x00 0xc0 0x00 0x00 0x00 0x00 0x3a 0xcd 0x00 0xc0 0xbf 0x00 0x00 0x02 0x19");
}
#endif

static const struct CMUnitTest amp_ns_tests[] = {
	cmocka_unit_test(test_ampere_decoder_registration),
	cmocka_unit_test(test_ampereone_decoder_registration),
	cmocka_unit_test(test_ampereone_vendor_data_registration),
	cmocka_unit_test(test_ampereone_database_tables),
#ifdef HAVE_AMPERE_OEM_SEL
	cmocka_unit_test_setup_teardown(test_ampere_oem_sel_disabled,
					ampere_oem_test_setup, ampere_oem_test_teardown),
	cmocka_unit_test_setup_teardown(test_ampere_oem_sel_report,
					ampere_oem_test_setup, ampere_oem_test_teardown),
#endif
};

int test_amp_ns(void)
{
	return RUN_FEATURE_GROUP("Ampere non-standard CPER", amp_ns_tests);
}
#endif

#ifdef HAVE_HISI_NS_DECODE
static void test_hisilicon_decoder_registration(void **state)
{
	assert_true(decoder_is_registered("c8b328a8-9917-4af6-9a13-2e08ab2e7586"));
	assert_true(decoder_is_registered("1f8161e1-55d6-41e6-bd10-7afd1dc5f7c5"));
	assert_true(decoder_is_registered("45534ea6-ce23-4115-8535-e07ab3aef91d"));
	assert_true(decoder_is_registered("b2889fc9-e7d7-4f9d-a867-af42e98be772"));
}

static const struct CMUnitTest hisi_ns_tests[] = {
	cmocka_unit_test(test_hisilicon_decoder_registration),
};

int test_hisi_ns(void)
{
	return RUN_FEATURE_GROUP("HiSilicon non-standard CPER", hisi_ns_tests);
}
#endif

#ifdef HAVE_JAGUAR_NS_DECODE
static void test_jaguarmicro_decoder_registration(void **state)
{
	assert_true(decoder_is_registered("82d78ba3-fa14-407a-ba0e-f3ba8170013c"));
	assert_true(decoder_is_registered("f9723053-2558-49b1-b58a-1c1a82492a62"));
	assert_true(decoder_is_registered("2d31de54-3037-4f24-a283-f69ca1ec0b9a"));
	assert_true(decoder_is_registered("dac80d69-0a72-4eba-8114-148ee344af06"));
	assert_true(decoder_is_registered("746f06fe-405e-451f-8d09-02e802ed984a"));
}

static void test_jaguarmicro_payload_lengths(void **state)
{
	static const char * const types[] = {
		"82d78ba3-fa14-407a-ba0e-f3ba8170013c",
		"f9723053-2558-49b1-b58a-1c1a82492a62",
		"2d31de54-3037-4f24-a283-f69ca1ec0b9a",
		"dac80d69-0a72-4eba-8114-148ee344af06",
		"746f06fe-405e-451f-8d09-02e802ed984a",
	};
	uint8_t short_payload[] = { 0 };
	struct ras_events ras = { 0 };
	struct ras_non_standard_event event = {
		.timestamp = "2026-08-25 00:00:00 +0000",
		.error = short_payload,
		.length = sizeof(short_payload),
	};
	struct trace_seq seq;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(types); i++) {
		trace_seq_init(&seq);
		assert_int_equal(ras_ns_test_decode(types[i], &ras, &seq,
						    &event), -1);
		trace_seq_terminate(&seq);
		assert_non_null(strstr(seq.buffer, "truncated payload"));
		trace_seq_destroy(&seq);
	}
}

static void test_jaguarmicro_minimum_type5_type6_payloads(void **state)
{
	struct jm_payload5_type_sec payload5 = { 0 };
	struct jm_payload6_type_sec payload6 = { 0 };
	struct ras_events ras = { 0 };
	struct ras_non_standard_event event = {
		.timestamp = "2026-08-25 00:00:00 +0000",
	};
	struct trace_seq seq;

	payload5.common_head.val_bits = BIT(JM_COMMON_VALID_REG_ARRAY_SIZE);
	event.error = (const uint8_t *)&payload5;
	event.length = offsetof(struct jm_payload5_type_sec, common_tail) +
		       sizeof(struct jm_common_sec_tail);
	trace_seq_init(&seq);
	assert_int_equal(ras_ns_test_decode("dac80d69-0a72-4eba-8114-148ee344af06",
					    &ras, &seq, &event), 0);
	trace_seq_destroy(&seq);

	payload6.common_head.val_bits = BIT(JM_COMMON_VALID_REG_ARRAY_SIZE);
	event.error = (const uint8_t *)&payload6;
	event.length = offsetof(struct jm_payload6_type_sec, common_tail) +
		       sizeof(struct jm_common_sec_tail);
	trace_seq_init(&seq);
	assert_int_equal(ras_ns_test_decode("746f06fe-405e-451f-8d09-02e802ed984a",
					    &ras, &seq, &event), 0);
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest jaguar_ns_tests[] = {
	cmocka_unit_test(test_jaguarmicro_decoder_registration),
	cmocka_unit_test(test_jaguarmicro_payload_lengths),
	cmocka_unit_test(test_jaguarmicro_minimum_type5_type6_payloads),
};

int test_jaguar_ns(void)
{
	return RUN_FEATURE_GROUP("JaguarMicro non-standard CPER", jaguar_ns_tests);
}
#endif

#ifdef HAVE_NVIDIA_NS_DECODE
static void decode_nvidia(const char *uuid, struct trace_seq *seq,
			  const void *payload, uint32_t length, int expected)
{
	struct ras_non_standard_event event = {
		.error = payload,
		.length = length,
	};
	struct ras_events ras = { 0 };

	trace_seq_init(seq);
	assert_int_equal(ras_ns_test_decode(uuid, &ras, seq, &event), expected);
	trace_seq_terminate(seq);
}

static void test_nvidia_decoder(void **state)
{
	struct nvidia_cper_sec payload = {
		.signature = "NVIDIA",
		.error_type = 1,
		.number_regs = 0,
	};
	struct trace_seq seq;

	assert_true(decoder_is_registered(NVIDIA_GRACE_SEC_TYPE_UUID));
	assert_true(decoder_is_registered(NVIDIA_VERA_SEC_TYPE_UUID));
	decode_nvidia(NVIDIA_GRACE_SEC_TYPE_UUID, &seq, &payload, sizeof(payload), 0);
	assert_non_null(strstr(seq.buffer, "Signature: NVIDIA\n"));
	assert_null(strstr(seq.buffer, "Data truncated"));
	trace_seq_destroy(&seq);
}

static void test_nvidia_grace_bounds(void **state)
{
	struct nvidia_cper_sec payload = {
		.error_type = 0x4141,
		.number_regs = 1,
	};
	struct trace_seq seq;

	memcpy(payload.signature, "0123456789abcdef", sizeof(payload.signature));
	decode_nvidia(NVIDIA_GRACE_SEC_TYPE_UUID, &seq, &payload, sizeof(payload), 0);
	assert_non_null(strstr(seq.buffer, "Signature: 0123456789abcdef\n"));
	assert_non_null(strstr(seq.buffer, "Data truncated"));
	trace_seq_destroy(&seq);

	decode_nvidia(NVIDIA_GRACE_SEC_TYPE_UUID, &seq, &payload, sizeof(payload) - 1, -1);
	assert_non_null(strstr(seq.buffer, "NVIDIA CPER section too small"));
	trace_seq_destroy(&seq);
}

static void test_nvidia_vera_context_count(void **state)
{
	/* Event and CPU headers followed by 17 empty opaque contexts. */
	uint8_t payload[64 + 17 * 16] = { 1, 17, [34] = 32 };
	struct trace_seq seq;
	size_t i;

	for (i = 64; i < sizeof(payload); i += 16)
		payload[i] = 16;

	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, sizeof(payload), 0);
	assert_non_null(strstr(seq.buffer, "context[16]: version="));
	trace_seq_destroy(&seq);

	/* The missing last context must not hide the valid prefix. */
	payload[1]++;
	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, sizeof(payload), -1);
	assert_non_null(strstr(seq.buffer, "context[16]: version="));
	assert_non_null(strstr(seq.buffer, "context[17]: Malformed"));
	trace_seq_destroy(&seq);
}

static void test_nvidia_vera_mixed_contexts(void **state)
{
	static const struct {
		uint8_t event[32], cpu[40], padded[32], legacy[19];
		uint8_t pair64[32], pair32[32], value64[32], value32[32];
	} payload = {
		.event = { 1, 6 },
		.cpu = { 1, 0, 40 },
		.padded = { 32, [12] = 1, [16] = 0xaa },
		.legacy = { 16, [12] = 3, [16] = 0xbb, 0xcc, 0xdd },
		/* The three legacy data bytes leave the next header unaligned. */
		.pair64 = { 32, [8] = 1, [12] = 16, [16] = 1,
			    [23] = 0xa1, [24] = 2, [31] = 0xb2 },
		.pair32 = { 32, [8] = 2, [12] = 8, [16] = 3, [20] = 4 },
		.value64 = { 32, [8] = 3, [12] = 8, [16] = 5, [23] = 0xc5 },
		.value32 = { 32, [8] = 4, [12] = 4, [16] = 6 },
	};
	struct trace_seq seq;

	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, &payload, sizeof(payload), 0);
	assert_non_null(strstr(seq.buffer, "context[0]_opaque_prefix: aa\n"));
	assert_non_null(strstr(seq.buffer, "context[1]_opaque_prefix: bbccdd\n"));
	assert_non_null(strstr(seq.buffer, "addr=0xa100000000000001 val=0xb200000000000002"));
	assert_non_null(strstr(seq.buffer, "addr=0x00000003 val=0x00000004"));
	assert_non_null(strstr(seq.buffer, "context[4].value[0]: 0xc500000000000005"));
	assert_non_null(strstr(seq.buffer, "context[5].value[0]: 0x00000006"));
	trace_seq_destroy(&seq);
}

static void test_nvidia_vera_bounds(void **state)
{
	static const struct {
		uint32_t length;
		size_t offset;
		uint8_t value;
		const char *diagnostic;
	} cases[] = {
		{ 31, 0, 1, "Malformed" },	/* Short event header */
		{ 32, 0, 2, "Unsupported" },	/* Unknown event version */
		{ 32, 2, 1, "Unsupported" },	/* Non-CPU source */
		{ 63, 0, 1, "Malformed" },	/* Short CPU info */
		{ 96, 33, 1, "Unsupported" },	/* CPU info major */
		{ 96, 34, 31, "Malformed" },	/* Short CPU info size */
		{ 96, 34, 65, "Malformed" },	/* CPU info past end */
		{ 96, 64, 0, "context[0]: Malformed" },	/* Zero context size */
		{ 96, 64, 20, "context[0]: Malformed" },	/* Missing alignment */
		{ 96, 64, 16, "context[0]: Malformed" },	/* Header-only numeric size */
		{ 96, 72, 5, "context[0]: Unsupported" },	/* Unknown format */
		{ 96, 76, 3, "context[0]: Malformed" },	/* Partial value */
		{ 96, 79, 0xff, "context[0]: Malformed" },	/* Oversized data */
		{ 95, 0, 1, "context[0]: Malformed" },	/* Missing padding */
	};
	struct trace_seq seq;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		/* Start each case with one 32-bit value in a padded context. */
		uint8_t payload[96] = {
			1, 1, [34] = 32, [64] = 32, [72] = 4, [76] = 4,
		};

		payload[cases[i].offset] = cases[i].value;
		decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, cases[i].length, -1);
		assert_non_null(strstr(seq.buffer, cases[i].diagnostic));
		trace_seq_destroy(&seq);
	}
}

static void test_nvidia_vera_pcie(void **state)
{
	/* Nine register pairs followed by the metadata validity mask. */
	uint8_t payload[640] = {
		1, 1, [16] = 'P', 'C', 'I', 'e', [34] = 32,
		[64] = 16, [76] = 0x30, 0x02,
		[80] = 1, [88] = 2, [208] = 3, [216] = 4, [224] = 5,
	};
	struct trace_seq seq;

	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, sizeof(payload), 0);
	assert_non_null(strstr(seq.buffer, "format=0 format_version=0 context_size=16 data_size=560"));
	assert_non_null(strstr(seq.buffer, "opaque_prefix: 01000000000000000200000000000000\n"));
	assert_non_null(strstr(seq.buffer, "context[0]_entries: 9\n"));
	assert_non_null(strstr(seq.buffer, "reg[8]: addr=0x0000000000000003 val=0x0000000000000004"));
	assert_null(strstr(seq.buffer, "reg[9]"));
	trace_seq_destroy(&seq);

	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, sizeof(payload) - 1, -1);
	trace_seq_destroy(&seq);

	/* Require the complete signature, including its padding. */
	payload[21] = 1;
	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, sizeof(payload), 0);
	assert_null(strstr(seq.buffer, "context[0].reg["));
	trace_seq_destroy(&seq);

	payload[21] = 0;
	payload[76] = 0x2c;
	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, sizeof(payload), 0);
	assert_null(strstr(seq.buffer, "context[0].reg["));
	trace_seq_destroy(&seq);

	/* A numeric context still requires complete address/value pairs. */
	payload[72] = 1;
	decode_nvidia(NVIDIA_VERA_SEC_TYPE_UUID, &seq, payload, sizeof(payload), -1);
	assert_non_null(strstr(seq.buffer, "context[0]: Malformed"));
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest nvidia_ns_tests[] = {
	cmocka_unit_test(test_nvidia_decoder),
	cmocka_unit_test(test_nvidia_grace_bounds),
	cmocka_unit_test(test_nvidia_vera_context_count),
	cmocka_unit_test(test_nvidia_vera_mixed_contexts),
	cmocka_unit_test(test_nvidia_vera_bounds),
	cmocka_unit_test(test_nvidia_vera_pcie),
};

int test_nvidia_ns(void)
{
	return RUN_FEATURE_GROUP("NVIDIA non-standard CPER", nvidia_ns_tests);
}
#endif

#ifdef HAVE_YITIAN_NS_DECODE
static void test_yitian_decoder_registration(void **state)
{
	struct yitian_ddr_payload_type_sec payload = {
		.header.type = YITIAN_RAS_TYPE_DDR,
	};
	struct ras_non_standard_event event = {
		.timestamp = "2026-08-25 00:00:00 +0000",
		.error = (const uint8_t *)&payload,
		.length = sizeof(payload),
	};
	struct ras_events ras = { 0 };
	struct trace_seq seq;
	const char *type = "a6980811-16ea-4e4d-b936-fb00a23ff29c";

	assert_true(decoder_is_registered(type));
	trace_seq_init(&seq);
	assert_int_equal(ras_ns_test_decode(type, &ras, &seq, &event), 0);
	trace_seq_destroy(&seq);
}

static const struct CMUnitTest yitian_ns_tests[] = {
	cmocka_unit_test(test_yitian_decoder_registration),
};

int test_yitian_ns(void)
{
	return RUN_FEATURE_GROUP("Yitian non-standard CPER", yitian_ns_tests);
}
#endif

#ifdef HAVE_ABRT_REPORT
REGISTER_TEST(TEST_GROUP_ACTIONS, test_abrt_report, 0);
#endif
#ifdef HAVE_CPU_FAULT_ISOLATION
REGISTER_TEST(TEST_GROUP_ACTIONS, test_cpu_isolation, 0);
#endif
#ifdef HAVE_MEMORY_CE_PFA
REGISTER_TEST(TEST_GROUP_ACTIONS, test_memory_ce_pfa, 0);
#endif
#ifdef HAVE_MEMORY_ROW_CE_PFA
REGISTER_TEST(TEST_GROUP_ACTIONS, test_memory_row_ce_pfa, 0);
#endif
#ifdef HAVE_OPENBMC_UNIFIED_SEL
REGISTER_TEST(TEST_GROUP_ACTIONS, test_openbmc_sel, 0);
#endif
#ifdef HAVE_BMC_GENERIC
REGISTER_TEST(TEST_GROUP_ACTIONS, test_bmc_generic, 0);
#endif
#ifdef HAVE_PCIE_EDPC
REGISTER_TEST(TEST_GROUP_ACTIONS, test_pcie_edpc, 0);
#endif
#ifdef HAVE_ERST
REGISTER_TEST(TEST_GROUP_EVENTS, test_erst, 0);
#endif
REGISTER_TEST(TEST_GROUP_DATABASE, test_database, 0);
#ifdef HAVE_NON_STANDARD
REGISTER_TEST(TEST_GROUP_ARM_EVENTS, test_non_standard, 0);
#endif
#ifdef HAVE_AMP_NS_DECODE
REGISTER_TEST(TEST_GROUP_ARM_EVENTS, test_amp_ns, 0);
#endif
#ifdef HAVE_HISI_NS_DECODE
REGISTER_TEST(TEST_GROUP_ARM_EVENTS, test_hisi_ns, 0);
#endif
#ifdef HAVE_JAGUAR_NS_DECODE
REGISTER_TEST(TEST_GROUP_ARM_EVENTS, test_jaguar_ns, 0);
#endif
#ifdef HAVE_NVIDIA_NS_DECODE
REGISTER_TEST(TEST_GROUP_ARM_EVENTS, test_nvidia_ns, 0);
#endif
#ifdef HAVE_YITIAN_NS_DECODE
REGISTER_TEST(TEST_GROUP_ARM_EVENTS, test_yitian_ns, 0);
#endif
