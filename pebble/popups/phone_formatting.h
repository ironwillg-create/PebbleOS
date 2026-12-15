/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>

//! Copies the full name, collapsing runs of spaces and trimming outer ones.
//! @param full_name String containing the full name
//! @param destination buffer to copy the name into.
//! @param length Size of the destination buffer.
//! @return false, with destination left empty, if the name does not fit.
bool phone_format_caller_name_full(const char *full_name, char *destination, size_t length);

//! Turns every word after the first one into an initial.
//! e.g. Katharine Claire Berry -> Katharine C. B.
//! @param full_name String containing the full name
//! @param destination buffer to copy the abbreviated name into.
//! @param length Size of the destination buffer.
void phone_format_caller_name(const char *full_name, char *destination, size_t length);

//! Splits a caller into the name and an optional company: "Name, Company" becomes "Name" and
//! "Company". A phone number after the name is dropped, and a caller with no name at all is a
//! number, grouped as (219) 555-0148 when it is North American.
//! @param caller The caller as the phone sent it
//! @param name buffer for the name, or the number.
//! @param name_length Size of the name buffer.
//! @param company buffer for the company, left empty when there is none.
//! @param company_length Size of the company buffer.
void phone_format_caller_split(const char *caller, char *name, size_t name_length, char *company,
                               size_t company_length);

//! Formats a call's elapsed time as M:SS, or H:MM:SS from an hour on.
//! @param seconds Elapsed seconds; a negative value counts as 0.
//! @param destination buffer for the text.
//! @param length Size of the destination buffer.
void phone_format_call_duration(int seconds, char *destination, size_t length);

//! Forces 2 line formatting on international phone numbers as well as
//! most long distance phone numbers (where required by format and length)
//! e.g. +55 408-555-1212 becomes
//! +55 408
//! 555-1212
//! @param phone_number String containing original phone number
//! @param formatted_phone_number buffer to copy the formatted phone number into.
//! @param length Size of the destination buffer.
void phone_format_phone_number(const char *phone_number, char *formatted_phone_number,
                               size_t length);
