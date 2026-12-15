/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <clar.h>
#include <popups/phone_formatting.h>

// Stubs
///////////////////////////////////////////////////////////

// Tests
///////////////////////////////////////////////////////////

#define NAME_LENGTH 32
#define E_ACUTE     "\xc3\x89"

static const char GUARD_CHAR = 'F';
static const char *GUARD_REFERENCE = "FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF";

void test_phone_formatting__name_single(void) {
  char dest[NAME_LENGTH];
  phone_format_caller_name("Katharine", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Katharine");
}

void test_phone_formatting__name_multiple(void) {
  char dest[NAME_LENGTH];
  phone_format_caller_name("Katharine Claire Berry", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Katharine C. B.");
}

void test_phone_formatting__name_double_space(void) {
  char dest[NAME_LENGTH];
  phone_format_caller_name("Katharine  Berry", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Katharine B.");
}

void test_phone_formatting__name_trailing_space(void) {
  char dest[NAME_LENGTH];
  phone_format_caller_name("Katharine Berry ", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Katharine B.");

  memset(dest, 0, NAME_LENGTH);
  phone_format_caller_name("Katharine Berry  ", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Katharine B.");
}

void test_phone_formatting__single_name_trailing_space(void) {
  char dest[NAME_LENGTH];
  phone_format_caller_name("Katharine ", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Katharine");

  memset(dest, 0, NAME_LENGTH);
  phone_format_caller_name("Katharine  ", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Katharine");
}

void test_phone_formatting__multibyte_initial(void) {
  char dest[NAME_LENGTH];

  phone_format_caller_name("Donut " E_ACUTE "clair", dest, NAME_LENGTH);

  cl_assert_equal_s(dest, "Donut " E_ACUTE ".");
}

void test_phone_formatting__overflowing_single_name(void) {
  const size_t buffer_length = 10;
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  phone_format_caller_name("Pankajavalli", dest, buffer_length);

  cl_assert_equal_s(dest, "Pankajava");
  cl_assert_equal_m(dest + buffer_length, GUARD_REFERENCE, NAME_LENGTH - buffer_length);
}

void test_phone_formatting__overflowing_first_name(void) {
  const size_t buffer_length = 10;
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  phone_format_caller_name("Pankajavalli Balamarugan", dest, buffer_length);

  cl_assert_equal_s(dest, "Pankajava");
  cl_assert_equal_m(dest + buffer_length, GUARD_REFERENCE, NAME_LENGTH - buffer_length);
}

void test_phone_formatting__overflowing_space(void) {
  const size_t buffer_length = 10;
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  phone_format_caller_name("Katharine Berry", dest, buffer_length);

  cl_assert_equal_s(dest, "Katharine");
  cl_assert_equal_m(dest + buffer_length, GUARD_REFERENCE, buffer_length);
}

void test_phone_formatting__overflowing_initial(void) {
  const size_t buffer_length = 12;
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  phone_format_caller_name("Katharine Berry", dest, buffer_length);

  cl_assert_equal_s(dest, "Katharine");
  cl_assert_equal_m(dest + buffer_length, GUARD_REFERENCE, buffer_length);
}

void test_phone_formatting__overflowing_multibyte_initial(void) {
  const size_t buffer_length = 9;
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  // This wouldn't overflow if E_ACUTE was one byte.
  phone_format_caller_name("Donut " E_ACUTE "clair", dest, buffer_length);

  cl_assert_equal_s(dest, "Donut");
  cl_assert_equal_m(dest + buffer_length, GUARD_REFERENCE, NAME_LENGTH - buffer_length);
}

void test_phone_formatting__full_name(void) {
  char dest[NAME_LENGTH];

  cl_assert(phone_format_caller_name_full("Katharine Claire Berry", dest, NAME_LENGTH));
  cl_assert_equal_s(dest, "Katharine Claire Berry");
}

void test_phone_formatting__full_name_spaces(void) {
  char dest[NAME_LENGTH];

  cl_assert(phone_format_caller_name_full("  Katharine   Berry  ", dest, NAME_LENGTH));
  cl_assert_equal_s(dest, "Katharine Berry");

  cl_assert(phone_format_caller_name_full("   ", dest, NAME_LENGTH));
  cl_assert_equal_s(dest, "");
}

void test_phone_formatting__full_name_multibyte(void) {
  char dest[NAME_LENGTH];

  cl_assert(phone_format_caller_name_full("Donut " E_ACUTE "clair", dest, NAME_LENGTH));
  cl_assert_equal_s(dest, "Donut " E_ACUTE "clair");
}

void test_phone_formatting__full_name_exact_fit(void) {
  const size_t buffer_length = 16;
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  // 15 bytes and a null, the trailing space does not count.
  cl_assert(phone_format_caller_name_full("Katharine Berry ", dest, buffer_length));
  cl_assert_equal_s(dest, "Katharine Berry");
  cl_assert_equal_m(dest + buffer_length, GUARD_REFERENCE, NAME_LENGTH - buffer_length);
}

void test_phone_formatting__full_name_overflowing(void) {
  const size_t buffer_length = 15;
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  cl_assert(!phone_format_caller_name_full("Katharine Berry", dest, buffer_length));
  cl_assert_equal_s(dest, "");
  cl_assert_equal_m(dest + buffer_length, GUARD_REFERENCE, NAME_LENGTH - buffer_length);
}

void test_phone_formatting__full_name_empty_buffer(void) {
  char dest[NAME_LENGTH];
  memset(dest, GUARD_CHAR, NAME_LENGTH);

  cl_assert(!phone_format_caller_name_full("Katharine", dest, 0));
  cl_assert_equal_m(dest, GUARD_REFERENCE, NAME_LENGTH);
}

void test_phone_formatting__phone_number_intl_std(void) {
  char test_number[] = "+55 408-555-1212";
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "+55 408\n555-1212");
}

void test_phone_formatting__phone_number_intl_parens(void) {
  char test_number[] = "+55 (408) 555-1212";
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "+55 (408)\n555-1212");
}

void test_phone_formatting__phone_number_long_distance_parens(void) {
  char test_number[] = "(608) 555-1212"; // typical format on android
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "(608)\n555-1212");
}

void test_phone_formatting__phone_number_long_distance_parens_plus(void) {
  char test_number[] = "+1 (608) 555-1212"; // typical format on iOS
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "+1 (608)\n555-1212");
}

void test_phone_formatting__phone_number_long_distance_parens_plus_leading_ltor_ancs(void) {
  char test_number[] = "+1 (608) 555-1212"; // typical format on iOS
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "+1 (608)\n555-1212");
}

void test_phone_formatting__phone_number_long_distance_uk(void) {
  char test_number[] = "12345-123456";
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "12345\n123456");
}

void test_phone_formatting__phone_number_intl_germany(void) {
  char test_number[] = "+49 030 90 26 0"; // Berlin, Rotes Rathaus
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "+49 030\n90 26 0");
}

void test_phone_formatting__phone_number_std_germany(void) {
  char test_number[] = "030 90 26 0"; // Berlin, Rotes Rathaus
  int dest_len = sizeof(test_number) + 1;
  char *dest = malloc(dest_len); // malloc'd memory is protected by DUMA

  phone_format_phone_number(test_number, dest, dest_len);

  cl_assert_equal_s(dest, "030 90 26 0");
}

void test_phone_formatting__split_name_only(void) {
  char name[NAME_LENGTH];
  char company[NAME_LENGTH];
  phone_format_caller_split("Pat Kowalski", name, NAME_LENGTH, company, NAME_LENGTH);

  cl_assert_equal_s(name, "Pat Kowalski");
  cl_assert_equal_s(company, "");
}

void test_phone_formatting__split_company(void) {
  char name[64];
  char company[64];
  phone_format_caller_split("Christopher Montgomery-Alvarez, Montgomery Custom Homes", name,
                            sizeof(name), company, sizeof(company));

  cl_assert_equal_s(name, "Christopher Montgomery-Alvarez");
  cl_assert_equal_s(company, "Montgomery Custom Homes");
}

void test_phone_formatting__split_trailing_number(void) {
  char name[NAME_LENGTH];
  char company[NAME_LENGTH];
  phone_format_caller_split("Pat Kowalski, ICC - (219) 555-0148", name, NAME_LENGTH, company,
                            NAME_LENGTH);

  cl_assert_equal_s(name, "Pat Kowalski");
  cl_assert_equal_s(company, "ICC");
}

void test_phone_formatting__split_keeps_short_digits(void) {
  char name[NAME_LENGTH];
  char company[NAME_LENGTH];
  phone_format_caller_split("Lot 12 Crew", name, NAME_LENGTH, company, NAME_LENGTH);

  cl_assert_equal_s(name, "Lot 12 Crew");
}

void test_phone_formatting__split_bare_number(void) {
  char name[NAME_LENGTH];
  char company[NAME_LENGTH];
  phone_format_caller_split("+12195550148", name, NAME_LENGTH, company, NAME_LENGTH);
  cl_assert_equal_s(name, "(219) 555-0148");
  cl_assert_equal_s(company, "");

  phone_format_caller_split("219.555.0148", name, NAME_LENGTH, company, NAME_LENGTH);
  cl_assert_equal_s(name, "(219) 555-0148");

  phone_format_caller_split("+49 30 90260", name, NAME_LENGTH, company, NAME_LENGTH);
  cl_assert_equal_s(name, "+49 30 90260");
}

void test_phone_formatting__split_non_ascii_name(void) {
  char name[NAME_LENGTH];
  char company[NAME_LENGTH];
  phone_format_caller_split(E_ACUTE "lise", name, NAME_LENGTH, company, NAME_LENGTH);

  cl_assert_equal_s(name, E_ACUTE "lise");
}

void test_phone_formatting__split_small_buffers(void) {
  char name[8];
  char company[4];
  phone_format_caller_split("Katharine, Pebble", name, sizeof(name), company, sizeof(company));

  cl_assert_equal_s(name, "Kathari");
  cl_assert_equal_s(company, "");
}

void test_phone_formatting__duration(void) {
  char text[16];
  phone_format_call_duration(0, text, sizeof(text));
  cl_assert_equal_s(text, "0:00");
  phone_format_call_duration(-5, text, sizeof(text));
  cl_assert_equal_s(text, "0:00");
  phone_format_call_duration(83, text, sizeof(text));
  cl_assert_equal_s(text, "1:23");
  phone_format_call_duration(3599, text, sizeof(text));
  cl_assert_equal_s(text, "59:59");
  phone_format_call_duration(3723, text, sizeof(text));
  cl_assert_equal_s(text, "1:02:03");
}
