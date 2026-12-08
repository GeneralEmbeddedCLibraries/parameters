# Changelog
All notable changes to this project/module will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.0.0/),
and this project/module adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

---
## Unreleased

### Added
 - String (*ePAR_TYPE_STR*) and byte array (*ePAR_TYPE_BARRAY*) parameter types. In the table *.max.u32* is the capacity (up to *PAR_CFG_STRING_BARRAY_MAX_SIZE*, a new setting required in par_cfg.h, at most 254), *.min.u32* the minimum length, *.def.str* / *.def.barray* the default; *PAR_BARRAY()* builds a byte array default (length byte, then data).
 - API for these types:
    + par_set_string, par_set_barray: copy under the mutex, refuse a length outside [min, max] and control characters in a string
    + par_get_string, par_get_barray: copy under the mutex (no pointer to the live value, so a value is never read half written)
 - On change callback and validation of these types get pointers (*.str*, *.barray* as len|data)
 - *par_nvm_init()* checks that all persistent parameters fit the NVM region
 - *par_is_value_valid()*: whether a set would accept a numeric value (within [min, max] and accepted by the registered validation), without writing it. For a menu that offers only the accepted values, and to check a value loaded from the NVM after the validation is registered.

### Changed
 - NVM object data size follows the parameter type: 1, 2 or 4 bytes for scalars, capacity + 1 for strings and byte arrays (was 4 bytes for every parameter). New NVM signature: a region in the old layout is rewritten with the defaults at the first start, stored values are lost once.
 - A stored object whose size does not match the table (type or capacity changed) is not loaded, and the region is rewritten with the loaded values (*ePAR_WAR_NVM_REWRITTEN*)
 - Generic *par_set*, *par_get* and *par_get_default* return *ePAR_ERROR_TYPE* for string and byte array parameters

### Fixed
 - A CRC error in one NVM object reset every parameter (the whole region was rewritten with the defaults). Now, when ID and size of the damaged object still fit a stored parameter, only that parameter keeps its default, its object is written again in place and the loading goes on (*ePAR_WAR_SET_TO_DEF*). Only when ID or size are damaged too (the next object cannot be found) is the region rewritten, with the values loaded so far and the defaults for the rest. An object is written in one NVM write (header and data together), so a power loss can damage only the object being written.
 - Registering the same on change callback or validation object twice linked it to itself: every set of its parameter looped forever. A second registration is now refused (*ePAR_ERROR*, assert), the end of the list is found by walking it (no static tail pointer), a new entry gets its link cleared, and *par_deinit()* clears both lists so they can be registered again after the next *par_init()*.
 - An NVM read error at start-up (header or an object) left the NVM LUT empty or partial. A later save of a parameter missing from the LUT got address 0 and wrote its object over the header, so the next start reset every parameter. Now a read is repeated up to 3 times, a read error that stays sets all parameters to default and rewrites the region (new LUT), and the LUT lookup counts only valid entries: a parameter that is not in the LUT is not written (*ePAR_ERROR_NVM*). An unused entry (ID 0, address 0) matched the parameter with ID 0.
 - *par_set_n_save()* stored the value only on *ePAR_OK*: a value limited to [min, max] (*ePAR_WAR_LIMITED*) changed in RAM but not in the NVM. It now stores when the set has no error and the stored value changed (compared before and after the set, not with the requested value).
 - A new persistent parameter appended to an NVM region without stored objects was written at address 8 (inside the header)
 - `par_nvm_load_all()`: the loop that adds persistent parameters missing from NVM read the configuration of the last loaded parameter (`par_num`) instead of the looped one (`i`). A persistent parameter added to the table after the NVM region was written was not added to the LUT, its save wrote to the header address, and the next start-up rewrote all parameters with their defaults.

---
## V3.0.1 - 29.01.2026

### Fixed
 - Fixed strict atomic store/load usage (problem occured when used with Segger Runtime Library-RTL)

### Removed
 - Removed *utils* module dependency

---
## V3.0.0 - 26.01.2026

### Added
 - Introduce new warning when seting parameter value out of range - *WAR_LIMITED*
 - Introduce new error for mutex when failing to obtain mutex
 - Added generic *PAR_GET* and *PAR_SET* macros
 - Added set & get API for individual data type
    + par_get_u8
    + par_get_i8
    + par_get_u16
    + par_get_i16
    + par_get_u32
    + par_get_i32
    + par_get_f32
    + par_set_u8
    + par_set_i8
    + par_set_u16
    + par_set_i16
    + par_set_u32
    + par_set_i32
    + par_set_f32    
    + par_set_u8_fast
    + par_set_i8_fast
    + par_set_u16_fast
    + par_set_i16_fast
    + par_set_u32_fast
    + par_set_i32_fast
    + par_set_f32_fast       
 - Improved RAM consumption space for parameter values
 - On parameter value change callbacks
 - Added new API for getting parameter configurations
    + par_get_name
    + par_get_desc
    + par_get_unit
    + par_get_access
    + par_is_persistant
 - Improved parameter table validation checker

### Changed
 - Forced all enums to C99 integer types

---
## V2.2.0 - 06.12.2024

### Added
 - Added new API functions
    + par_has_changed
    + par_get_type
    + par_get_range
    + par_set_n_save

### Changed
 - Cleaning up code, adding internal functions for setting parameters by it's data types

---
## V2.1.0 - 15.02.2023

### Changed
 - Parameter NVM management introduce nvm_sync function
 - Cross-compatibility criteria with NVM change 

---
## V2.0.0 - 13.02.2023
### Added
 - Added NVM initialization (Issue #19: Add NVM init)
 - Added de-initialization function

### Changed
 - Changed API calls: Get initialization function prototype change

### Fixes
 - Alignment of API calls (Issue #20: Allign all API calls)
 - Fix parameter NVM storage. For flash end memory device there was bug due to not completely re-writing header

---
## V1.3.0 - 28.09.2022
### Added
 - Adding parameter description to configuration table
 - Updated readme

### Fixes
 - Minor comments corrections

---
## V1.2.0 - 23.11.2021
### Added
 - Change storage policy to build consecutive par nvm objects in order to save space and to be back-compatible with older FW
 - Change API functions so that major of functions returns statuses

---
## V1.0.1 - 25.06.2021
### Added
- Added copyright notice

---
## V1.0.0 - 24.06.2021
### Added
- Parameters definitions via config table
- Live values inside RAM 
- Multiple configuration options
- Set/Get parameters functions
- NVM support
- Unique par table ID based on hash functions
- All platform/config dependent stuff are defined by user via interface files
- Parameter storing into fixed predefined NVM memory based only on its ID. 

