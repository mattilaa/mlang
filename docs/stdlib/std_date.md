# std::date

Module file: `stdlib/std/date.mla`

### Types
- `date_time`
- `civil_date`
- `YearMonthDay` (alias of `CivilDate`)
- `YearMonth` (checked year/month without a day; year range matches `Year`)
- `Year` (checked proleptic Gregorian year in `-32767..32767`)
- `Day` (checked day-of-month component)
- `MonthDay` and `MonthDayLast` (recurring month/day calendar values)
- `Weekday` (`Sunday` through `Saturday`, with Sunday=`0`)
- `Month` (`January` through `December`, numbered `1..12`)
- `YearMonthWeekday` and `YearMonthWeekdayLast`
- `YearMonthDayLast`
- `utc_offset`
- `time_zone`

### API
- `now() -> date_time`
- `unix_now() -> i64`
- `utc() -> utc_offset`
- `offset_seconds(seconds: i32) -> utc_offset`
- `offset_hours_minutes(hours: i32, minutes: i32) -> utc_offset`
- `local_offset() -> utc_offset`
- `local_offset_at(timestamp: i64) -> utc_offset`
- `from_unix(timestamp: i64, offset: utc_offset) -> date_time`
- `from_unix_utc(timestamp: i64) -> date_time`
- `from_unix_local(timestamp: i64) -> date_time`
- `load_timezone(name: str8) -> result<time_zone, str8>`
- `from_unix_tz(timestamp: i64, zone: time_zone) -> date_time`
- `to_unix(dt: date_time, offset: utc_offset) -> i64`
- `to_unix_utc(dt: date_time) -> i64`
- `to_unix_tz(dt: date_time, zone: time_zone) -> i64`
- `timezone_offset_at(zone: time_zone, timestamp: i64) -> utc_offset`
- `format_iso8601(dt: date_time) -> str8`
- `utc_iso_ms(epoch_ns: i64) -> str8` formats Unix epoch nanoseconds as UTC
  ISO-8601 with millisecond precision, including pre-epoch values.
- `format_iso8601_offset(dt: date_time, offset: utc_offset) -> str8`
- `format_offset(offset: utc_offset) -> str8`
- `format_date(dt: date_time) -> str8`
- `format_time(dt: date_time) -> str8`
- `is_leap_year(year: i32) -> bool`
- `make_year(value) -> option<Year>` validates the C++20 chrono year range;
  `year_number`, `is_valid_year`, `add_years`, `year_is_leap`, and
  `days_in_year` provide checked conversion, arithmetic, and calendar queries.
- `years_between(first, last) -> option<i64>` returns the signed year
  difference (`last - first`) for valid typed years.
- `make_year_month_from_parts(year, month)` combines typed `Year` and `Month`
  values into a `YearMonth`.
- `days_in_month(year: i32, month: i32) -> i32`
- `month_from_number(value)` and `month_number(value)` convert between a
  checked numeric month and the typed `Month`; `is_valid_month` validates a
  typed value. `add_months_to_month(month, offset)` wraps within the year, and
  `month_days(month, year)` returns the calendar length of the month.
- `make_day(value) -> option<Day>`, `day_number`, and `is_valid_day` provide a
  checked C++20-style day component. `add_days_to_day` follows `chrono::day`
  modulo-32 arithmetic and may produce representable day zero; the validity
  query distinguishes it from a real day-of-month.
- `make_civil_date_from_parts(year, month, day)` combines typed `Year`,
  `Month`, and `Day`, returning `None` for invalid combinations such as April
  31 or February 29 in a common year.
- `make_year_month_day_last(year, month)` creates a checked
  `YearMonthDayLast`; `year_month_day_last_day` returns its leap-aware `Day`
  component, and `resolve_year_month_day_last` produces the corresponding
  `YearMonthDay`/`CivilDate`.
- `is_valid_civil_date(year: i32, month: i32, day: i32) -> bool`
- `make_year_month(year, month) -> option<YearMonth>` constructs a checked
  month value; `is_valid_year_month` validates one directly.
- `add_year_month_months(value, offset)` normalizes month arithmetic across
  years, and `add_year_month_years(value, offset)` preserves the month while
  shifting the year. Invalid months and results outside `i32` years return
  `None`.
- `months_between(first, last) -> option<i64>` returns the signed number of
  calendar months from the first valid `YearMonth` to the second.
- `year_month_first_day(value)` and `year_month_last_day(value)` return the
  first or final `CivilDate` of a valid month, including leap-year February.
- `make_month_day(month, day)` validates a recurring month/day pair; February
  29 is allowed and resolves only in leap years through
  `resolve_month_day(value, year)`. `make_month_day_last(month)` and
  `resolve_month_day_last(value, year)` represent and resolve the final day of
  a month, accounting for leap years.
- `to_sys_days(year, month, day) -> option<i64>` converts a valid Gregorian
  date to days since 1970-01-01, following C++20 `std::chrono::sys_days`.
- `from_sys_days(days: i64) -> option<civil_date>` performs the inverse and
  returns `None` when the year is outside the representable `i32` range.
- `weekday_from_sys_days(days: i64) -> i32` returns Sunday as `0` through
  Saturday as `6`.
- `weekday_of(date: civil_date) -> option<Weekday>` returns a typed weekday for
  a valid date. `weekday_from_sys_days_typed` gives the typed form for a day
  count.
- `weekday_c_encoding` and `weekday_iso_encoding` convert a typed weekday to
  Sunday-based `0..6` or ISO Monday-based `1..7` numbering. The corresponding
  `weekday_from_c_encoding` and `weekday_from_iso_encoding` functions validate
  and convert those encodings, returning `None` when out of range.
- `add_weekdays(day, offset)` adds a signed number of days modulo seven,
  including negative offsets and very large `i64` values.
- `nth_weekday_of_month(year, month, weekday, occurrence)` returns an optional
  date for the first through fifth occurrence of a weekday
  (`year_month_weekday` style); nonexistent fifth occurrences return `None`.
- `last_weekday_of_month(year, month, weekday)` returns the final occurrence
  of a weekday (`year_month_weekday_last` style). Weekday numbers use
  Sunday=`0` through Saturday=`6`.
- `make_year_month_weekday(year, month, weekday, occurrence)` and
  `make_year_month_weekday_last(year, month, weekday)` construct checked,
  typed calendar specifications using `Weekday`. Resolve them with
  `resolve_year_month_weekday` or `resolve_year_month_weekday_last`; resolution
  returns `None` for invalid fields or a nonexistent nth occurrence (such as a
  fifth Monday in a four-Monday month).
- `to_iso_week_date(date)` and `from_iso_week_date(iso)` convert between civil
  dates and ISO week dates (Monday=`1` through Sunday=`7`), including week-year
  rollover at New Year. Invalid dates and nonexistent week 53 values return
  `None`.
- `add_civil_days(date: civil_date, offset: i64) -> option<civil_date>` adds
  days using calendar arithmetic and returns `None` when the date is invalid or
  the resulting year is outside `i32`.
- `days_between(first, last) -> option<i64>` returns the signed day distance
  from the first valid date to the second.
- `add_civil_months(date, offset) -> option<civil_date>` adds calendar months
  while preserving the day field, like C++20 `year_month_day + months`. The
  result may be invalid when the destination month is shorter; validate it
  with `is_valid_civil_date` before converting it to epoch days.
- `add_civil_years(date, offset) -> option<civil_date>` adds years while
  preserving month and day, like C++20 `year_month_day + years`. Moving a leap
  day to a common year can produce an invalid date, which must be checked.

`std::date` supports Unix UTC timestamps in whole seconds. Timezone support is
provided as fixed UTC offsets (`utc_offset`), system-local conversions, and named
system timezones (`time_zone`). Unix-like platforms load IANA/zoneinfo names such
as `Europe/Helsinki` from the OS timezone database. Windows uses Windows system
timezone IDs such as `FLE Standard Time`.

Civil calendar helpers use the proleptic Gregorian calendar and are independent
of time zones. Invalid month/day combinations are rejected by `to_sys_days`;
leap years follow the divisible-by-4, century, and 400-year rules.

Example:

```mla
mod std::date;
use std::date::*;

let utc_dt: date_time = from_unix_utc(0);
let helsinki: utc_offset = offset_hours_minutes(2, 0);
let local_dt: date_time = from_unix(0, helsinki);

let ts: i64 = to_unix(local_dt, helsinki);
let s: str8 = format_iso8601_offset(local_dt, helsinki);

let zone_r: result<time_zone, str8> = load_timezone("Europe/Helsinki");
if !zone_r.is_err() {
    let zone: time_zone = zone_r.unwrap();
    let zoned: date_time = from_unix_tz(1704067200, zone);
    let zone_offset: utc_offset = timezone_offset_at(zone, 1704067200);
    let zoned_text: str8 = format_iso8601_offset(zoned, zone_offset);
}
```
