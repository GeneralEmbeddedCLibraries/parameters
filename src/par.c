// Copyright (c) 2026 Ziga Miklosic
// All Rights Reserved
// This software is under MIT licence (https://opensource.org/licenses/MIT)
////////////////////////////////////////////////////////////////////////////////
/**
*@file      par.c
*@brief     Device parameters API functions
*@author    Ziga Miklosic
*@email     ziga.miklosic@gmail.com
*@author    Matej Otic
*@email     otic.matej@dancing-bits.com
*@date      29.01.2026
*@version   V3.0.1
*/
////////////////////////////////////////////////////////////////////////////////
/**
*@addtogroup PARAMETERS_API
* @{ <!-- BEGIN GROUP -->
*/
////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////
// Includes
////////////////////////////////////////////////////////////////////////////////
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stdatomic.h>

#include "par.h"
#include "par_nvm.h"
#include "../../par_if.h"

////////////////////////////////////////////////////////////////////////////////
// Definitions
////////////////////////////////////////////////////////////////////////////////

/**
 *  Parameter value union must stay 4 bytes (table row size, NVM and
 *  callback interface). String and byte array values are pointers.
 */
_Static_assert( 4U == sizeof( par_type_t ), "Parameter value union must be 4 bytes!" );

/**
 *  String and byte array capacity must allow at least one character/byte
 */
_Static_assert( PAR_CFG_STRING_BARRAY_MAX_SIZE >= 1U, "PAR_CFG_STRING_BARRAY_MAX_SIZE must be at least 1!" );

/**
 *  RAM buffer size of a string or byte array parameter
 *
 *  Capacity + 1: string text with its '\0', or byte array length byte
 *  followed by the data bytes (len|data).
 */
#define PAR_BUF_SIZE(p_cfg)             ((p_cfg)->max.u32 + 1U )

////////////////////////////////////////////////////////////////////////////////
// Variables
////////////////////////////////////////////////////////////////////////////////

/**
 *     Initialization guard
 */
static bool gb_is_init = false;

/**
 *      Parameter callback functions
 */
static par_on_change_cb_t * gp_par_cb = NULL;

/**
 *      Parameter validation functions
 */
static par_validation_t * gp_par_validations = NULL;

/**
 *  Parameter live values divided by its type in RAM
 */
static _Atomic uint8_t *    gpu8_par_value = NULL;
static _Atomic int8_t  *    gpi8_par_value = NULL;
static _Atomic uint16_t *   gpu16_par_value = NULL;
static _Atomic int16_t  *   gpi16_par_value = NULL;
static _Atomic uint32_t *   gpu32_par_value = NULL;
static _Atomic int32_t  *   gpi32_par_value = NULL;
static _Atomic float32_t *  gpf32_par_value = NULL;

/**
 *  Parameter live values of string and byte array type in RAM
 *
 *  @note   Each parameter has a buffer of capacity + 1 bytes (see
 *          PAR_BUF_SIZE). The buffers are not atomic: they are written
 *          and copied only under the parameter mutex.
 */
static uint8_t * gpu8_par_buf = NULL;

/**
 *  Scratch buffer of a string or byte array set
 *
 *  @note   Used under the parameter mutex only. Holds the new byte array
 *          (len|data) for the validation, then the old value for the on
 *          change callback.
 */
static uint8_t gu8_par_scratch[ PAR_CFG_STRING_BARRAY_MAX_SIZE + 1U ] = { 0 };

/**
 *  Address offset by parameter enumeration
 *
 *  @note   Index into the value array of the parameter type. For string
 *          and byte array parameters it is the byte offset of the
 *          parameter buffer in "gpu8_par_buf".
 */
static uint32_t gu32_par_offset[ ePAR_NUM_OF ] = { 0 };

/**
 *  Private getters and setters
 */
#define PAR_GET_U8_PRIV(par_num)        atomic_load_explicit( &gpu8_par_value[gu32_par_offset[par_num]], memory_order_relaxed )
#define PAR_GET_I8_PRIV(par_num)        atomic_load_explicit( &gpi8_par_value[gu32_par_offset[par_num]], memory_order_relaxed )
#define PAR_GET_U16_PRIV(par_num)       atomic_load_explicit( &gpu16_par_value[gu32_par_offset[par_num]], memory_order_relaxed )
#define PAR_GET_I16_PRIV(par_num)       atomic_load_explicit( &gpi16_par_value[gu32_par_offset[par_num]], memory_order_relaxed )
#define PAR_GET_U32_PRIV(par_num)       atomic_load_explicit( &gpu32_par_value[gu32_par_offset[par_num]], memory_order_relaxed )
#define PAR_GET_I32_PRIV(par_num)       atomic_load_explicit( &gpi32_par_value[gu32_par_offset[par_num]], memory_order_relaxed )

#define PAR_GET_F32_PRIV(par_num)       atomic_load_explicit( &gpf32_par_value[gu32_par_offset[par_num]], memory_order_relaxed )

#define PAR_SET_U8_PRIV(par_num, val)   atomic_store_explicit( &gpu8_par_value[gu32_par_offset[par_num]], val, memory_order_relaxed )
#define PAR_SET_I8_PRIV(par_num, val)   atomic_store_explicit( &gpi8_par_value[gu32_par_offset[par_num]], val, memory_order_relaxed )
#define PAR_SET_U16_PRIV(par_num, val)  atomic_store_explicit( &gpu16_par_value[gu32_par_offset[par_num]], val, memory_order_relaxed )
#define PAR_SET_I16_PRIV(par_num, val)  atomic_store_explicit( &gpi16_par_value[gu32_par_offset[par_num]], val, memory_order_relaxed )
#define PAR_SET_U32_PRIV(par_num, val)  atomic_store_explicit( &gpu32_par_value[gu32_par_offset[par_num]], val, memory_order_relaxed )
#define PAR_SET_I32_PRIV(par_num, val)  atomic_store_explicit( &gpi32_par_value[gu32_par_offset[par_num]], val, memory_order_relaxed )

#define PAR_SET_F32_PRIV(par_num, val)  atomic_store_explicit( &gpf32_par_value[gu32_par_offset[par_num]], val, memory_order_relaxed )

/**
 *  Private access to the buffer of a string or byte array parameter
 */
#define PAR_GET_BUF_PRIV(par_num)       ( &gpu8_par_buf[gu32_par_offset[par_num]] )

#if ( PAR_CFG_DEBUG_EN )

    /**
     *     Status strings
     */
    static const char * gs_status[] =
    {
        "OK",

        "ERROR",
        "ERROR INIT",
        "ERROR NVM",
        "ERROR CRC",
        "ERROR TYPE",
        "ERROR MUTEX",
        "ERROR_VALUE",

        "WARN SET TO DEF",
        "WARN NVM REWRITTEN",
        "NO PERSISTENT",
        "LIMITED",
    };
#endif

////////////////////////////////////////////////////////////////////////////////
// Function Prototypes
////////////////////////////////////////////////////////////////////////////////
static void         par_allocate_ram_space          (void);
static par_status_t par_check_table_validy          (const par_cfg_t * const p_par_cfg);
static bool         par_is_str_barray_cfg_valid     (const par_cfg_t * const p_par_cfg);
static bool         par_is_text_valid               (const char * const p_str, const uint32_t len);
static void         par_raise_on_change_callback    (const par_num_t par_num, const par_type_t new_val, const par_type_t old_val);
static bool         par_validate_value              (const par_num_t par_num, const par_type_t val);
static bool         par_is_in_range                 (const par_num_t par_num, const par_type_t val);


////////////////////////////////////////////////////////////////////////////////
// Functions
////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////
/**
*        Allocate space for live parameter values
*
* @return       Pointer to allocated RAM space for parameter values
*/
////////////////////////////////////////////////////////////////////////////////
static void par_allocate_ram_space(void)
{
    uint32_t total_size = 0;
    void * mem = NULL;

    // Group 32-bit types first - Alignment safety
    uint32_t group32_size = 0, group32_count = 0;
    for ( par_num_t par_it = 0; par_it < ePAR_NUM_OF; par_it++ )
    {
        if (    ( ePAR_TYPE_U32 == par_get_type(par_it))
           ||   ( ePAR_TYPE_I32 == par_get_type(par_it))
           ||   ( ePAR_TYPE_F32 == par_get_type(par_it)))
        {
            gu32_par_offset[par_it] = group32_count;
            group32_size += 4;
            group32_count++;
        }
    }

    // Group 16-bit types second
    uint32_t group16_size = 0, group16_count = 0;
    for ( par_num_t par_it = 0; par_it < ePAR_NUM_OF; par_it++ )
    {
        if (    ( ePAR_TYPE_U16 == par_get_type(par_it))
           ||   ( ePAR_TYPE_I16 == par_get_type(par_it)))
        {
            gu32_par_offset[par_it] = group16_count;
            group16_size += 2;
            group16_count++;
        }
    }

    // Group 8-bit types last
    uint32_t group8_size = 0, group8_count = 0;
    for ( par_num_t par_it = 0; par_it < ePAR_NUM_OF; par_it++ )
    {
        if (    ( ePAR_TYPE_U8 == par_get_type(par_it))
           ||   ( ePAR_TYPE_I8 == par_get_type(par_it)))
        {
            gu32_par_offset[par_it] = group8_count;
            group8_size += 1;
            group8_count++;
        }
    }

    // String and byte array buffers after the 8-bit types (byte access only)
    uint32_t group_buf_size = 0;
    for ( par_num_t par_it = 0; par_it < ePAR_NUM_OF; par_it++ )
    {
        if (    ( ePAR_TYPE_STR == par_get_type(par_it))
           ||   ( ePAR_TYPE_BARRAY == par_get_type(par_it)))
        {
            gu32_par_offset[par_it] = group_buf_size;
            group_buf_size += PAR_BUF_SIZE( par_get_config(par_it));
        }
    }

    // Calculate full RAM size and allocate memory in single shot
    total_size = group32_size + group16_size + group8_size + group_buf_size;
    mem = malloc(total_size);

    // 32-bit vars share the first part of the memory
    gpu32_par_value = mem;
    gpf32_par_value = mem;
    gpi32_par_value = mem;

    // 16-bit vars share the middle part of the memory
    gpu16_par_value = mem + group32_size;
    gpi16_par_value = mem + group32_size;

    // 8-bit vars share the last part of the memory
    gpu8_par_value = mem + group32_size + group16_size;
    gpi8_par_value = mem + group32_size + group16_size;

    // String and byte array buffers share the end of the memory
    // NOTE: Cleared to empty values (string "", byte array length 0), as
    //       setting the default compares it with the current content
    gpu8_par_buf = mem + group32_size + group16_size + group8_size;
    memset( gpu8_par_buf, 0, group_buf_size );

    PAR_DBG_PRINT( "Total RAM consumption for parameters value: %d bytes", total_size );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Check that parameter table is correctly defined
*
* @param[in]    p_par_cfg - Pointer to parameters table
* @return       status    - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
static par_status_t par_check_table_validy(const par_cfg_t * const p_par_cfg)
{
    par_status_t status = ePAR_OK;

    // For each parameter
    for ( uint32_t i = 0; i < ePAR_NUM_OF; i++ )
    {
        // Compare parameters IDs
        for ( uint32_t j = 0; j < ePAR_NUM_OF; j++ )
        {
            if ( i != j )
            {
                // Check for two identical IDs
                if ( p_par_cfg[i].id == p_par_cfg[j].id )
                {
                    status = ePAR_ERROR_INIT;
                    PAR_DBG_PRINT( "ERR, Two parameters have the same ID %d!", p_par_cfg[i].id );
                    PAR_ASSERT( 0 );
                    break;
                }
            }
        }

        /**
         *     Check for correct MIN, MAX and DEF value definitions
         *
         *    1. Check that MAX is larger than MIN
         *    2. Check that DEF is equal or less than MAX
         *    3. Check that DEF is equal or more than MIN
         */
        PAR_ASSERT(( ePAR_TYPE_U8 == p_par_cfg[i].type )     ? ((( p_par_cfg[i].min.u8 < p_par_cfg[i].max.u8 ) && ( p_par_cfg[i].def.u8 <= p_par_cfg[i].max.u8 )) && (  p_par_cfg[i].min.u8 <= p_par_cfg[i].def.u8 )) : ( 1 ));
        PAR_ASSERT(( ePAR_TYPE_I8 == p_par_cfg[i].type )     ? ((( p_par_cfg[i].min.i8 < p_par_cfg[i].max.i8 ) && ( p_par_cfg[i].def.i8 <= p_par_cfg[i].max.i8 )) && (  p_par_cfg[i].min.i8 <= p_par_cfg[i].def.i8 )) : ( 1 ));
        PAR_ASSERT(( ePAR_TYPE_U16 == p_par_cfg[i].type )    ? ((( p_par_cfg[i].min.u16 < p_par_cfg[i].max.u16 ) && ( p_par_cfg[i].def.u16 <= p_par_cfg[i].max.u16 )) && (  p_par_cfg[i].min.u16 <= p_par_cfg[i].def.u16 )) : ( 1 ));
        PAR_ASSERT(( ePAR_TYPE_I16 == p_par_cfg[i].type )    ? ((( p_par_cfg[i].min.i16 < p_par_cfg[i].max.i16 ) && ( p_par_cfg[i].def.i16 <= p_par_cfg[i].max.i16 )) && (  p_par_cfg[i].min.i16 <= p_par_cfg[i].def.i16 )) : ( 1 ));
        PAR_ASSERT(( ePAR_TYPE_U32 == p_par_cfg[i].type )    ? ((( p_par_cfg[i].min.u32 < p_par_cfg[i].max.u32 ) && ( p_par_cfg[i].def.u32 <= p_par_cfg[i].max.u32 )) && (  p_par_cfg[i].min.u32 <= p_par_cfg[i].def.u32 )) : ( 1 ));
        PAR_ASSERT(( ePAR_TYPE_I32 == p_par_cfg[i].type )    ? ((( p_par_cfg[i].min.i32 < p_par_cfg[i].max.i32 ) && ( p_par_cfg[i].def.i32 <= p_par_cfg[i].max.i32 )) && (  p_par_cfg[i].min.i32 <= p_par_cfg[i].def.i32 )) : ( 1 ));
        PAR_ASSERT(( ePAR_TYPE_F32 == p_par_cfg[i].type )    ? ((( p_par_cfg[i].min.f32 < p_par_cfg[i].max.f32 ) && ( p_par_cfg[i].def.f32 <= p_par_cfg[i].max.f32 )) && (  p_par_cfg[i].min.f32 <= p_par_cfg[i].def.f32 )) : ( 1 ));

        // String and byte array: capacity, minimum length and default value
        if (    ( ePAR_TYPE_STR == p_par_cfg[i].type )
            ||  ( ePAR_TYPE_BARRAY == p_par_cfg[i].type ))
        {
            if ( false == par_is_str_barray_cfg_valid( &p_par_cfg[i] ))
            {
                status = ePAR_ERROR_INIT;
                PAR_DBG_PRINT( "ERR, Parameter %d string/byte array definition invalid!", i );
                PAR_ASSERT( 0 );
                break;
            }
        }

        // Parameter shall have a description and the name
        if (( NULL == p_par_cfg[i].name ) || ( NULL == p_par_cfg[i].desc ))
        {
            status = ePAR_ERROR_INIT;
            PAR_DBG_PRINT( "ERR, Parameter %d definition incomplete!", i );
            PAR_ASSERT( 0 );
            break;
        }
        else
        {
            // ',' is prohibited in parameter description
            // NOTE: ',' is used as column separator and will break PC tool side parser logic in case of usage in description!
            if ( NULL != strchr(p_par_cfg[i].desc, ','))
            {
                status = ePAR_ERROR_INIT;
                PAR_DBG_PRINT( "ERR, Parameter %d description contains comma!", i );
                PAR_ASSERT( 0 );
                break;
            }
        }
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Check definition of a string or byte array parameter
*
*   1. Capacity (max) from 1 to PAR_CFG_STRING_BARRAY_MAX_SIZE
*   2. Minimum length (min) not above capacity
*   3. Default value defined, its length within [min, max]
*   4. Default string without control characters
*
* @param[in]    p_par_cfg - Pointer to parameter configuration
* @return       True if definition is valid
*/
////////////////////////////////////////////////////////////////////////////////
static bool par_is_str_barray_cfg_valid(const par_cfg_t * const p_par_cfg)
{
    bool     valid   = true;
    uint32_t def_len = 0U;

    // Capacity and minimum length
    if (    ( p_par_cfg->max.u32 < 1U )
        ||  ( p_par_cfg->max.u32 > PAR_CFG_STRING_BARRAY_MAX_SIZE )
        ||  ( p_par_cfg->min.u32 > p_par_cfg->max.u32 ))
    {
        valid = false;
    }

    // String default: text within [min, max] characters
    else if ( ePAR_TYPE_STR == p_par_cfg->type )
    {
        if ( NULL == p_par_cfg->def.str )
        {
            valid = false;
        }
        else
        {
            // NOTE: Limited search, one character over capacity is enough to detect too long default
            def_len = strnlen( p_par_cfg->def.str, p_par_cfg->max.u32 + 1U );

            if (    ( def_len < p_par_cfg->min.u32 )
                ||  ( def_len > p_par_cfg->max.u32 )
                ||  ( false == par_is_text_valid( p_par_cfg->def.str, def_len )))
            {
                valid = false;
            }
        }
    }

    // Byte array default: length byte within [min, max]
    else
    {
        if ( NULL == p_par_cfg->def.barray )
        {
            valid = false;
        }
        else
        {
            def_len = p_par_cfg->def.barray[0];

            if (    ( def_len < p_par_cfg->min.u32 )
                ||  ( def_len > p_par_cfg->max.u32 ))
            {
                valid = false;
            }
        }
    }

    return valid;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Check that text has no control characters
*
* @note     Control characters (0x01-0x1F, 0x7F) would break the line based
*           CLI and the PC tool. Bytes 0x80-0xFF are allowed: they are the
*           font codes of the national characters.
*
* @param[in]    p_str   - Pointer to text
* @param[in]    len     - Number of characters to check
* @return       True if text is valid
*/
////////////////////////////////////////////////////////////////////////////////
static bool par_is_text_valid(const char * const p_str, const uint32_t len)
{
    bool valid = true;

    for ( uint32_t i = 0U; ( i < len ) && ( true == valid ); i++ )
    {
        const uint8_t ch = (uint8_t) p_str[i];

        if (( ch < 0x20U ) || ( 0x7FU == ch ))
        {
            valid = false;
        }
    }

    return valid;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Check and raise callback
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    new_val - New parameter value
* @param[in]    old_val - Old parameter value
* @return       void
*/
////////////////////////////////////////////////////////////////////////////////
static void par_raise_on_change_callback(const par_num_t par_num, const par_type_t new_val, const par_type_t old_val)
{
    // Value changed
    if ( new_val.u32 != old_val.u32 )
    {
        for (const par_on_change_cb_t * cb = gp_par_cb; NULL != cb; cb=(*cb->next))
        {
            if ( par_num == cb->par_num )
            {
                cb->callback( par_num, new_val, old_val );
            }
        }
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Validated parameter value
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Parameter value
* @return       True if value is accepted
*/
////////////////////////////////////////////////////////////////////////////////
static bool par_validate_value(const par_num_t par_num, const par_type_t val)
{
    for (const par_validation_t * validation = gp_par_validations; NULL != validation; validation=(*validation->next))
    {
        if ( par_num == validation->par_num )
        {
            return validation->valid_func( par_num, val );
        }
    }

    // Return true if validation function is not registered for given parameter
    return true;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Check that a value is within the parameter range [min, max]
*
* @note     Numeric types only. A NaN fails both comparisons and is out of
*           range.
*
* @param[in]    par_num     - Parameter number (enumeration)
* @param[in]    val         - Value to check
* @return       is_in_range - true if min <= val <= max
*/
////////////////////////////////////////////////////////////////////////////////
static bool par_is_in_range(const par_num_t par_num, const par_type_t val)
{
    const par_range_t   range       = par_get_range( par_num );
    bool                is_in_range = false;

    switch ( par_get_type( par_num ))
    {
        case ePAR_TYPE_U8:
            is_in_range = (( range.min.u8 <= val.u8 ) && ( range.max.u8 >= val.u8 ));
            break;

        case ePAR_TYPE_I8:
            is_in_range = (( range.min.i8 <= val.i8 ) && ( range.max.i8 >= val.i8 ));
            break;

        case ePAR_TYPE_U16:
            is_in_range = (( range.min.u16 <= val.u16 ) && ( range.max.u16 >= val.u16 ));
            break;

        case ePAR_TYPE_I16:
            is_in_range = (( range.min.i16 <= val.i16 ) && ( range.max.i16 >= val.i16 ));
            break;

        case ePAR_TYPE_U32:
            is_in_range = (( range.min.u32 <= val.u32 ) && ( range.max.u32 >= val.u32 ));
            break;

        case ePAR_TYPE_I32:
            is_in_range = (( range.min.i32 <= val.i32 ) && ( range.max.i32 >= val.i32 ));
            break;

        case ePAR_TYPE_F32:
            is_in_range = (( range.min.f32 <= val.f32 ) && ( range.max.f32 >= val.f32 ));
            break;

        // Variable size value: the length is not known here
        case ePAR_TYPE_STR:
        case ePAR_TYPE_BARRAY:
        case ePAR_TYPE_NUM_OF:
        default:
            is_in_range = false;
            break;
    }

    return is_in_range;
}

////////////////////////////////////////////////////////////////////////////////
/**
* @} <!-- END GROUP -->
*/
////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////
/**
*@addtogroup API_FUNCTIONS
* @{ <!-- BEGIN GROUP -->
*
*   Following function are part of Device Parameter module API.
*/
////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////
/**
*        Device Parameters initialization
*
*    At init parameter table is being check for correct definition, allocation
*    in RAM space for parameters live values and additionaly interface to
*    platform is being done.
*
* @return   status - Status of initialization
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_init(void)
{
    par_status_t status = ePAR_OK;

    PAR_ASSERT( false == par_is_init());
    if ( false != par_is_init()) return ePAR_ERROR_INIT;

    // Check if par table is defined correctly
    status |= par_check_table_validy( par_cfg_get_table());

    // Allocate space in RAM
    par_allocate_ram_space();

    // Initialize parameter interface
    status |= par_if_init();

    // Init succeed
    PAR_ASSERT(ePAR_OK == status);
    if ( ePAR_OK == status )
    {
        gb_is_init = true;

        // Set all parameters to default
        par_set_all_to_default();

        #if ( 1 == PAR_CFG_NVM_EN )
            // Init and load parameters from NVM
            status |= par_nvm_init();
        #endif
    }

 	PAR_DBG_PRINT( "PAR: Parameters initialized with status: %s", par_get_status_str( status ));

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        De-initialize Device Parameters
*
* @return status - Status of de-initialization
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_deinit(void)
{
    par_status_t status = ePAR_OK;

    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    #if ( 1 == PAR_CFG_NVM_EN )
        // Init and load parameters from NVM
        status = par_nvm_deinit();
    #endif

    // Callbacks and validations are registered again after the next par_init()
    gp_par_cb           = NULL;
    gp_par_validations  = NULL;

    // Module de-initialized
    gb_is_init = false;

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get initialization flag
*
* @return       Initialization state
*/
////////////////////////////////////////////////////////////////////////////////
bool par_is_init(void)
{
    return gb_is_init;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set parameter value
*
* @note     Mandatory to cast input argument to appropriate type. E.g.:
*
* @code
*             float32_t my_val = 1.234f;
*             par_set( ePAR_MY_VAR, (float32_t*) &my_val );
* @endcode
*
* @note     Input is parameter number (enumeration) defined in par_cfg.h and not
*           parameter ID number!
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    p_val   - Pointer to value
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set(const par_num_t par_num, const void * p_val)
{
    par_status_t status = ePAR_OK;

    switch ( par_get_type(par_num))
    {
        case ePAR_TYPE_U8:
            status = par_set_u8( par_num, *(uint8_t*) p_val );
            break;

        case ePAR_TYPE_I8:
            status = par_set_i8( par_num, *(int8_t*) p_val );
            break;

        case ePAR_TYPE_U16:
            status = par_set_u16( par_num, *(uint16_t*) p_val );
            break;

        case ePAR_TYPE_I16:
            status = par_set_i16( par_num, *(int16_t*) p_val );
            break;

        case ePAR_TYPE_U32:
            status = par_set_u32( par_num, *(uint32_t*) p_val );
            break;

        case ePAR_TYPE_I32:
            status = par_set_i32( par_num, *(int32_t*) p_val );
            break;

        case ePAR_TYPE_F32:
            status = par_set_f32( par_num, *(float32_t*) p_val );
            break;

        // Variable size value: use par_set_string() / par_set_barray()
        case ePAR_TYPE_STR:
        case ePAR_TYPE_BARRAY:
            status = ePAR_ERROR_TYPE;
            break;

        case ePAR_TYPE_NUM_OF:
        default:
            PAR_ASSERT( 0 );
            return ePAR_ERROR_TYPE;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set parameter value by ID
*
* @param[in]    id      - Parameter ID number
* @param[in]    p_val   - Pointer to value
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_by_id(const uint16_t id, const void * p_val)
{
    par_num_t par_num;

    if ( ePAR_OK == par_get_num_by_id( id, &par_num ))
    {
        return par_set( par_num, p_val );
    }
    else
    {
        return ePAR_ERROR;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set unsigned 8-bit parameter
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_u8(const par_num_t par_num, const uint8_t val)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_U8 == par_get_type(par_num));
    if( ePAR_TYPE_U8 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const par_type_t old_val = {.u8 = PAR_GET_U8_PRIV( par_num )};

        // Validated parameter value
        if ( par_validate_value( par_num, (par_type_t){.u8 = val}))
        {
            status = par_set_u8_fast( par_num, val );
        }
        else
        {
            status = ePAR_ERROR_VALUE;
        }

        // Raise on change callback
        const par_type_t new_val = {.u8 = PAR_GET_U8_PRIV( par_num )};
        par_raise_on_change_callback( par_num, new_val, old_val );

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set signed 8-bit parameter
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_i8(const par_num_t par_num, const int8_t val)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_I8 == par_get_type(par_num));
    if( ePAR_TYPE_I8 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const par_type_t old_val = {.i8 = PAR_GET_I8_PRIV( par_num )};

        // Validated parameter value
        if ( par_validate_value( par_num, (par_type_t){.i8 = val}))
        {
            status = par_set_i8_fast( par_num, val );
        }
        else
        {
            status = ePAR_ERROR_VALUE;
        }

        // Raise on change callback
        const par_type_t new_val = {.i8 = PAR_GET_I8_PRIV( par_num )};
        par_raise_on_change_callback( par_num, new_val, old_val );

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set unsigned 16-bit parameter
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_u16(const par_num_t par_num, const uint16_t val)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_U16 == par_get_type(par_num));
    if( ePAR_TYPE_U16 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const par_type_t old_val = {.u16 = PAR_GET_U16_PRIV( par_num )};

        // Validated parameter value
        if ( par_validate_value( par_num, (par_type_t){.u16 = val}))
        {
            status = par_set_u16_fast( par_num, val );
        }
        else
        {
            status = ePAR_ERROR_VALUE;
        }

        // Raise on change callback
        const par_type_t new_val = {.u16 = PAR_GET_U16_PRIV( par_num )};
        par_raise_on_change_callback( par_num, new_val, old_val );

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set signed 16-bit parameter
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_i16(const par_num_t par_num, const int16_t val)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_I16 == par_get_type(par_num));
    if( ePAR_TYPE_I16 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const par_type_t old_val = {.i16 = PAR_GET_I16_PRIV( par_num )};

        // Validated parameter value
        if ( par_validate_value( par_num, (par_type_t){.i16 = val}))
        {
            status = par_set_i16_fast( par_num, val );
        }
        else
        {
            status = ePAR_ERROR_VALUE;
        }

        // Raise on change callback
        const par_type_t new_val = {.i16 = PAR_GET_I16_PRIV( par_num )};
        par_raise_on_change_callback( par_num, new_val, old_val );

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set unsigned 32-bit parameter
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_u32(const par_num_t par_num, const uint32_t val)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_U32 == par_get_type(par_num));
    if( ePAR_TYPE_U32 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const par_type_t old_val = {.u32 = PAR_GET_U32_PRIV( par_num )};

        // Validated parameter value
        if ( par_validate_value( par_num, (par_type_t){.u32 = val}))
        {
            status = par_set_u32_fast( par_num, val );
        }
        else
        {
            status = ePAR_ERROR_VALUE;
        }

        // Raise on change callback
        const par_type_t new_val = {.u32 = PAR_GET_U32_PRIV( par_num )};
        par_raise_on_change_callback( par_num, new_val, old_val );

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set signed 32-bit parameter
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_i32(const par_num_t par_num, const int32_t val)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_I32 == par_get_type(par_num));
    if( ePAR_TYPE_I32 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const par_type_t old_val = {.i32 = PAR_GET_I32_PRIV( par_num )};

        // Validated parameter value
        if ( par_validate_value( par_num, (par_type_t){.i32 = val}))
        {
            status = par_set_i32_fast( par_num, val );
        }
        else
        {
            status = ePAR_ERROR_VALUE;
        }

        // Raise on change callback
        const par_type_t new_val = {.i32 = PAR_GET_I32_PRIV( par_num )};
        par_raise_on_change_callback( par_num, new_val, old_val );

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set floating value parameter
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_f32(const par_num_t par_num, const float32_t val)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_F32 == par_get_type(par_num));
    if( ePAR_TYPE_F32 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const par_type_t old_val = {.f32 = PAR_GET_F32_PRIV( par_num )};

        // Validated parameter value
        if ( par_validate_value( par_num, (par_type_t){.f32 = val}))
        {
            status = par_set_f32_fast( par_num, val );
        }
        else
        {
            status = ePAR_ERROR_VALUE;
        }

        // Raise on change callback
        const par_type_t new_val = {.f32 = PAR_GET_F32_PRIV( par_num )};
        par_raise_on_change_callback( par_num, new_val, old_val );

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set unsigned 8-bit parameter fast
*
* @note Using *(volatile uint8_t*) prevents store tearing as explained
*       here: https://lwn.net/Articles/793253/
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_u8_fast(const par_num_t par_num, const uint8_t val)
{
    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_TYPE_U8 == par_get_type(par_num));

    const par_range_t range = par_get_range(par_num);

    if ( val > range.max.u8 )
    {
        PAR_SET_U8_PRIV( par_num, range.max.u8 );
        return ePAR_WAR_LIMITED;
    }
    else if ( val < range.min.u8 )
    {
        PAR_SET_U8_PRIV( par_num, range.min.u8 );
        return ePAR_WAR_LIMITED;
    }
    else
    {
        PAR_SET_U8_PRIV( par_num, val );
        return ePAR_OK;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set signed 8-bit parameter fast
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_i8_fast(const par_num_t par_num, const int8_t val)
{
    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_TYPE_I8 == par_get_type(par_num));

    const par_range_t range = par_get_range(par_num);

    if ( val > range.max.i8 )
    {
        PAR_SET_I8_PRIV( par_num, range.max.i8 );
        return ePAR_WAR_LIMITED;
    }
    else if ( val < range.min.i8 )
    {
        PAR_SET_I8_PRIV( par_num, range.min.i8 );
        return ePAR_WAR_LIMITED;
    }
    else
    {
        PAR_SET_I8_PRIV( par_num, val );
        return ePAR_OK;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set unsigned 16-bit parameter fast
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_u16_fast(const par_num_t par_num, const uint16_t val)
{
    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_TYPE_U16 == par_get_type(par_num));

    const par_range_t range = par_get_range(par_num);

    if ( val > range.max.u16 )
    {
        PAR_SET_U16_PRIV( par_num, range.max.u16 );
        return ePAR_WAR_LIMITED;
    }
    else if ( val < range.min.u16 )
    {
        PAR_SET_U16_PRIV( par_num, range.min.u16 );
        return ePAR_WAR_LIMITED;
    }
    else
    {
        PAR_SET_U16_PRIV( par_num, val );
        return ePAR_OK;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set signed 16-bit parameter fast
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_i16_fast(const par_num_t par_num, const int16_t val)
{
    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_TYPE_I16 == par_get_type(par_num));

    const par_range_t range = par_get_range(par_num);

    if ( val > range.max.i16 )
    {
        PAR_SET_I16_PRIV( par_num, range.max.i16 );
        return ePAR_WAR_LIMITED;
    }
    else if ( val < range.min.i16 )
    {
        PAR_SET_I16_PRIV( par_num, range.min.i16 );
        return ePAR_WAR_LIMITED;
    }
    else
    {
        PAR_SET_I16_PRIV( par_num, val );
        return ePAR_OK;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set unsigned 16-bit parameter fast
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_u32_fast(const par_num_t par_num, const uint32_t val)
{
    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_TYPE_U32 == par_get_type(par_num));

    const par_range_t range = par_get_range(par_num);

    if ( val > range.max.u32 )
    {
        PAR_SET_U32_PRIV( par_num, range.max.u32 );
        return ePAR_WAR_LIMITED;
    }
    else if ( val < range.min.u32 )
    {
        PAR_SET_U32_PRIV( par_num, range.min.u32 );
        return ePAR_WAR_LIMITED;
    }
    else
    {
        PAR_SET_U32_PRIV( par_num, val );
        return ePAR_OK;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set signed 32-bit parameter fast
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_i32_fast(const par_num_t par_num, const int32_t val)
{
    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_TYPE_I32 == par_get_type(par_num));

    const par_range_t range = par_get_range(par_num);

    if ( val > range.max.i32 )
    {
        PAR_SET_I32_PRIV( par_num, range.max.i32 );
        return ePAR_WAR_LIMITED;
    }
    else if ( val < range.min.i32 )
    {
        PAR_SET_I32_PRIV( par_num, range.min.i32 );
        return ePAR_WAR_LIMITED;
    }
    else
    {
        PAR_SET_I32_PRIV( par_num, val );
        return ePAR_OK;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set floating value parameter fast
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    val     - Value of parameter
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_f32_fast(const par_num_t par_num, const float32_t val)
{
    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_TYPE_F32 == par_get_type(par_num));

    const par_range_t range = par_get_range(par_num);

    if ( val > range.max.f32 )
    {
        PAR_SET_F32_PRIV( par_num, range.max.f32 );
        return ePAR_WAR_LIMITED;
    }
    else if ( val < range.min.f32 )
    {
        PAR_SET_F32_PRIV( par_num, range.min.f32 );
        return ePAR_WAR_LIMITED;
    }
    else
    {
        PAR_SET_F32_PRIV( par_num, val );
        return ePAR_OK;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set parameter to default value
*
* @pre    Parameters must be initialised before usage!
*
* @param[in]    par_num    - Parameter number (enumeration)
* @return       status     - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_to_default(const par_num_t par_num)
{
    par_status_t status = ePAR_OK;
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    switch ( par_get_type(par_num))
    {
        case ePAR_TYPE_STR:
            status = par_set_string( par_num, par_cfg->def.str );
            break;

        // Default is len|data
        case ePAR_TYPE_BARRAY:
            status = par_set_barray( par_num, &( par_cfg->def.barray[1] ), par_cfg->def.barray[0] );
            break;

        default:
            status = par_set( par_num, &( par_cfg->def ));
            break;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set all parameters to default value
*
* @pre    Parameters must be initialised before usage!
*
* @return    status - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_all_to_default(void)
{
    for ( par_num_t par_num = 0; par_num < ePAR_NUM_OF; par_num++ )
    {
        // Ignore return as it is not possible to return other that OK
        (void) par_set_to_default( par_num );
    }

    PAR_DBG_PRINT( "PAR: Setting all parameters to default" );
    return ePAR_OK;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter value
*
* @note     Mandatory to cast input argument to appropriate type. E.g.:
*
* @code
*             float32_t my_val = 0.0f;
*             par_get( ePAR_MY_VAR, (float32_t*) &my_val );
* @endcode
*
* @note         Input is parameter number (enumeration) defined in par_cfg.h and not
*               parameter ID number!
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[out]   p_val   - Parameter value
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_get(const par_num_t par_num, void * const p_val)
{
    switch ( par_get_type(par_num))
    {
        case ePAR_TYPE_U8:
            *(uint8_t*) p_val = par_get_u8(par_num);
            break;

        case ePAR_TYPE_I8:
            *(int8_t*) p_val = par_get_i8(par_num);
            break;

        case ePAR_TYPE_U16:
            *(uint16_t*) p_val = par_get_u16(par_num);
            break;

        case ePAR_TYPE_I16:
            *(int16_t*) p_val = par_get_i16(par_num);
            break;

        case ePAR_TYPE_U32:
            *(uint32_t*) p_val = par_get_u32(par_num);
            break;

        case ePAR_TYPE_I32:
            *(int32_t*) p_val = par_get_i32(par_num);
            break;

        case ePAR_TYPE_F32:
            *(float32_t*) p_val = par_get_f32(par_num);
            break;

        // Variable size value: use par_get_string() / par_get_barray()
        case ePAR_TYPE_STR:
        case ePAR_TYPE_BARRAY:
            return ePAR_ERROR_TYPE;

        case ePAR_TYPE_NUM_OF:
        default:
            PAR_ASSERT( 0 );
            return ePAR_ERROR_TYPE;
    }

    return ePAR_OK;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter value by ID
*
* @param[in]    id      - Parameter ID number
* @param[out]   p_val   - Pointer to value
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_get_by_id(const uint16_t id, void * const p_val)
{
    par_num_t par_num;

    if ( ePAR_OK == par_get_num_by_id( id, &par_num ))
    {
        return par_get( par_num, p_val );
    }
    else
    {
        return ePAR_ERROR;
    }
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get unsigned 8-bit parameter value
*
* @note Returning as *(volatile uint8_t*) prevent load tearing as explained
*       here: https://lwn.net/Articles/793253/
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       value   - Value of parameter
*/
////////////////////////////////////////////////////////////////////////////////
uint8_t par_get_u8(const par_num_t par_num)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_U8 == par_get_type(par_num));
    if( ePAR_TYPE_U8 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    return PAR_GET_U8_PRIV( par_num );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get signed 8-bit parameter value
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       value   - Value of parameter
*/
////////////////////////////////////////////////////////////////////////////////
int8_t par_get_i8(const par_num_t par_num)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_I8 == par_get_type(par_num));
    if( ePAR_TYPE_I8 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    return PAR_GET_I8_PRIV( par_num );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get unsigned 16-bit parameter value
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       value   - Value of parameter
*/
////////////////////////////////////////////////////////////////////////////////
uint16_t par_get_u16(const par_num_t par_num)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_U16 == par_get_type(par_num));
    if( ePAR_TYPE_U16 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    return PAR_GET_U16_PRIV( par_num );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get signed 16-bit parameter value
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       value   - Value of parameter
*/
////////////////////////////////////////////////////////////////////////////////
int16_t par_get_i16(const par_num_t par_num)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_I16 == par_get_type(par_num));
    if( ePAR_TYPE_I16 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    return PAR_GET_I16_PRIV( par_num );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get unsigned 32-bit parameter value
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       value   - Value of parameter
*/
////////////////////////////////////////////////////////////////////////////////
uint32_t par_get_u32(const par_num_t par_num)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_U32 == par_get_type(par_num));
    if( ePAR_TYPE_U32 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    return PAR_GET_U32_PRIV( par_num );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get signed 32-bit parameter value
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       value   - Value of parameter
*/
////////////////////////////////////////////////////////////////////////////////
int32_t par_get_i32(const par_num_t par_num)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_I32 == par_get_type(par_num));
    if( ePAR_TYPE_I32 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    return PAR_GET_I32_PRIV( par_num );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get floating value parameter value
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       value   - Value of parameter
*/
////////////////////////////////////////////////////////////////////////////////
float32_t par_get_f32(const par_num_t par_num)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_F32 == par_get_type(par_num));
    if( ePAR_TYPE_F32 != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    return PAR_GET_F32_PRIV( par_num );
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter default value
**
* @param[in]    par_num - Parameter number (enumeration)
* @param[out]   p_val   - Parameter default value
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_get_default(const par_num_t par_num, void * const p_val)
{
    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    switch ( par_get_type( par_num ))
    {
        case ePAR_TYPE_U8:
            *(uint8_t*) p_val = (uint8_t) par_get_config(par_num)->def.u8;
            break;

        case ePAR_TYPE_I8:
            *(int8_t*) p_val = (int8_t) par_get_config(par_num)->def.i8;
            break;

        case ePAR_TYPE_U16:
            *(uint16_t*) p_val = (uint16_t) par_get_config(par_num)->def.u16;
            break;

        case ePAR_TYPE_I16:
            *(int16_t*) p_val = (int16_t) par_get_config(par_num)->def.i16;
            break;

        case ePAR_TYPE_U32:
            *(uint32_t*) p_val = (uint32_t) par_get_config(par_num)->def.u32;
            break;

        case ePAR_TYPE_I32:
            *(int32_t*) p_val = (int32_t) par_get_config(par_num)->def.i32;
            break;

        case ePAR_TYPE_F32:
            *(float32_t*) p_val = (float32_t) par_get_config(par_num)->def.f32;
            break;

        // Variable size value: default is par_get_config()->def.str / .def.barray
        case ePAR_TYPE_STR:
        case ePAR_TYPE_BARRAY:
            return ePAR_ERROR_TYPE;

        case ePAR_TYPE_NUM_OF:
        default:
            PAR_ASSERT( 0 );
            return ePAR_ERROR_TYPE;
    }

    return ePAR_OK;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Check if parameter changed from its default value
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       true if parameter value has been changed
*/
////////////////////////////////////////////////////////////////////////////////
bool par_is_changed(const par_num_t par_num)
{
    switch ( par_get_type(par_num))
    {
        case ePAR_TYPE_U8:
            return (bool) (par_get_u8(par_num) != par_get_config(par_num)->def.u8);

        case ePAR_TYPE_I8:
            return (bool) (par_get_i8(par_num) != par_get_config(par_num)->def.i8);

        case ePAR_TYPE_U16:
            return (bool) (par_get_u16(par_num) != par_get_config(par_num)->def.u16);

        case ePAR_TYPE_I16:
            return (bool) (par_get_i16(par_num) != par_get_config(par_num)->def.i16);

        case ePAR_TYPE_U32:
            return (bool) (par_get_u32(par_num) != par_get_config(par_num)->def.u32);

        case ePAR_TYPE_I32:
            return (bool) (par_get_i32(par_num) != par_get_config(par_num)->def.i32);

        case ePAR_TYPE_F32:
            return (bool) (par_get_f32(par_num) != par_get_config(par_num)->def.f32);

        case ePAR_TYPE_STR:
            return (bool) ( 0 != strcmp((const char*) PAR_GET_BUF_PRIV( par_num ), par_get_config(par_num)->def.str ));

        // NOTE: Comparing len|data, a different length differs in the first byte
        case ePAR_TYPE_BARRAY:
            return (bool) ( 0 != memcmp( PAR_GET_BUF_PRIV( par_num ), par_get_config(par_num)->def.barray, par_get_config(par_num)->def.barray[0] + 1U ));

        case ePAR_TYPE_NUM_OF:
        default:
            PAR_ASSERT( 0 );
            return false;
    }

    return false;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Check if a value would be accepted by the parameter
*
*    The same checks as a set, without the set: the value must be within
*    [min, max] and the registered validation must accept it. Nothing is
*    written and no on change callback is raised.
*
* @note     A set limits a value outside [min, max] to the range
*           (ePAR_WAR_LIMITED); this function returns false for it.
*
* @note     The validation function is called with the mutex taken, as at a
*           set. A validation that also acts on the value (keeps it, marks
*           it as written) acts on it here too: ask only parameters whose
*           validation only checks.
*
* @note     Numeric types only: string and byte array parameters return false.
*
* @pre      Parameters must be initialised before usage!
*
* @param[in]    par_num     - Parameter number (enumeration)
* @param[in]    val         - Value to check, in the member of the parameter type
* @return       is_valid    - true if a set would store the value unchanged
*/
////////////////////////////////////////////////////////////////////////////////
bool par_is_value_valid(const par_num_t par_num, const par_type_t val)
{
    bool is_valid = false;

    PAR_ASSERT( true == par_is_init());
    PAR_ASSERT( ePAR_NUM_OF > par_num );
    PAR_ASSERT(( ePAR_TYPE_STR != par_get_type( par_num )) && ( ePAR_TYPE_BARRAY != par_get_type( par_num )));

    if  (   ( true == par_is_init())
        &&  ( ePAR_NUM_OF > par_num )
        &&  ( true == par_is_in_range( par_num, val )))
    {
        if ( ePAR_OK == par_if_aquire_mutex())
        {
            is_valid = par_validate_value( par_num, val );

            (void) par_if_release_mutex();
        }
    }

    return is_valid;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set string parameter
*
* @note     The text is copied into the parameter. It is refused (old value
*           stays) when its length is outside [min, max] characters, when it
*           has a control character (0x01-0x1F, 0x7F) or when the registered
*           validation refuses it.
*
* @note     Takes the parameter mutex: not for interrupts, and not from an
*           on change callback or validation of a parameter.
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    p_str   - Pointer to '\0' terminated text
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_string(const par_num_t par_num, const char * const p_str)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_STR == par_get_type(par_num));
    if ( ePAR_TYPE_STR != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Check input
    PAR_ASSERT( NULL != p_str );
    if ( NULL == p_str ) return ePAR_ERROR;

    const par_range_t range = par_get_range(par_num);

    // NOTE: Limited search, one character over capacity is enough to detect too long text
    const uint32_t len = strnlen( p_str, range.max.u32 + 1U );

    // Length within [min, max] and no control characters
    if (    ( len < range.min.u32 )
        ||  ( len > range.max.u32 )
        ||  ( false == par_is_text_valid( p_str, len )))
    {
        status = ePAR_ERROR_VALUE;
    }

    // Get mutex
    else if ( ePAR_OK == par_if_aquire_mutex())
    {
        char * const p_live = (char*) PAR_GET_BUF_PRIV( par_num );

        // Validated parameter value
        if ( false == par_validate_value( par_num, (par_type_t){ .str = p_str }))
        {
            status = ePAR_ERROR_VALUE;
        }

        // Value changed -> keep old value for the callback and store the new one
        else if ( 0 != strcmp( p_live, p_str ))
        {
            memcpy( gu8_par_scratch, p_live, strlen( p_live ) + 1U );

            // NOTE: memmove as the text may come from the live buffer itself
            memmove( p_live, p_str, len + 1U );

            // Raise on change callback
            par_raise_on_change_callback( par_num, (par_type_t){ .str = p_live }, (par_type_t){ .str = (const char*) gu8_par_scratch });
        }

        // Same value
        else
        {
            // No actions...
        }

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Set byte array parameter
*
* @note     The data is copied into the parameter. It is refused (old value
*           stays) when its size is outside [min, max] bytes or when the
*           registered validation refuses it.
*
* @note     Takes the parameter mutex: not for interrupts, and not from an
*           on change callback or validation of a parameter.
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[in]    p_val   - Pointer to data, may be NULL when size is 0
* @param[in]    size    - Number of data bytes
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_set_barray(const par_num_t par_num, const uint8_t * const p_val, const size_t size)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_BARRAY == par_get_type(par_num));
    if ( ePAR_TYPE_BARRAY != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Check input, data needed unless the array is empty
    PAR_ASSERT(( NULL != p_val ) || ( 0U == size ));
    if (( NULL == p_val ) && ( size > 0U )) return ePAR_ERROR;

    const par_range_t range = par_get_range(par_num);

    // Size within [min, max]
    if (( size < range.min.u32 ) || ( size > range.max.u32 ))
    {
        status = ePAR_ERROR_VALUE;
    }

    // Get mutex
    else if ( ePAR_OK == par_if_aquire_mutex())
    {
        uint8_t * const p_live = PAR_GET_BUF_PRIV( par_num );

        // New value as len|data in the scratch buffer for the validation
        gu8_par_scratch[0] = (uint8_t) size;

        if ( size > 0U )
        {
            memcpy( &gu8_par_scratch[1], p_val, size );
        }

        // Validated parameter value
        if ( false == par_validate_value( par_num, (par_type_t){ .barray = gu8_par_scratch }))
        {
            status = ePAR_ERROR_VALUE;
        }

        // Value changed (length or data) -> keep old value for the callback and store the new one
        else if (( p_live[0] != size ) || ( 0 != memcmp( &p_live[1], &gu8_par_scratch[1], size )))
        {
            memcpy( gu8_par_scratch, p_live, p_live[0] + 1U );

            // NOTE: memmove as the data may come from the live buffer itself,
            //       length written after the data for the same reason
            if ( size > 0U )
            {
                memmove( &p_live[1], p_val, size );
            }

            p_live[0] = (uint8_t) size;

            // Raise on change callback
            par_raise_on_change_callback( par_num, (par_type_t){ .barray = p_live }, (par_type_t){ .barray = gu8_par_scratch });
        }

        // Same value
        else
        {
            // No actions...
        }

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get string parameter value
*
* @note     Copies the value under the parameter mutex, safe while another
*           task sets the parameter. Not for interrupts, and not from an on
*           change callback or validation of a parameter (they get the value
*           as a pointer).
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[out]   p_buf   - Buffer for the text and its '\0'
* @param[in]    size    - Size of buffer in bytes
* @return       status  - Status of operation, ePAR_ERROR when the buffer is too small
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_get_string(const par_num_t par_num, char * const p_buf, const size_t size)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_STR == par_get_type(par_num));
    if ( ePAR_TYPE_STR != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Check input
    PAR_ASSERT( NULL != p_buf );
    if ( NULL == p_buf ) return ePAR_ERROR;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        const char * const p_live = (const char*) PAR_GET_BUF_PRIV( par_num );
        const size_t       len    = strlen( p_live );

        // Buffer must hold the text and its '\0'
        if ( size > len )
        {
            memcpy( p_buf, p_live, len + 1U );
        }
        else
        {
            status = ePAR_ERROR;
        }

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get byte array parameter value
*
* @note     Copies the value under the parameter mutex, safe while another
*           task sets the parameter. Not for interrupts, and not from an on
*           change callback or validation of a parameter (they get the value
*           as a pointer).
*
* @param[in]    par_num - Parameter number (enumeration)
* @param[out]   p_buf   - Buffer for the data
* @param[in,out] p_size - In: size of buffer, out: number of data bytes copied
*                         (unchanged on error)
* @return       status  - Status of operation, ePAR_ERROR when the buffer is too small
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_get_barray(const par_num_t par_num, uint8_t * const p_buf, size_t * const p_size)
{
    par_status_t status = ePAR_OK;

    // Check initialization
    PAR_ASSERT( true == par_is_init());
    if ( true != par_is_init()) return ePAR_ERROR_INIT;

    // Check for invalid type
    PAR_ASSERT( ePAR_TYPE_BARRAY == par_get_type(par_num));
    if ( ePAR_TYPE_BARRAY != par_get_type(par_num)) return ePAR_ERROR_TYPE;

    // Check input
    PAR_ASSERT(( NULL != p_buf ) && ( NULL != p_size ));
    if (( NULL == p_buf ) || ( NULL == p_size )) return ePAR_ERROR;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        // Buffer is len|data
        const uint8_t * const p_live = PAR_GET_BUF_PRIV( par_num );
        const size_t          len    = p_live[0];

        // Buffer must hold the data
        if ( *p_size >= len )
        {
            memcpy( p_buf, &p_live[1], len );
            *p_size = len;
        }
        else
        {
            status = ePAR_ERROR;
        }

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter configurations
*
* @note  In case parameter is not found it return NULL!
*
* @param[in]    par_num  - Parameter number (enumeration)
* @return       Parameter configuration
*/
////////////////////////////////////////////////////////////////////////////////
const par_cfg_t * par_get_config(const par_num_t par_num)
{
    // Invalid parameter
    PAR_ASSERT( par_num < ePAR_NUM_OF );
    if ( par_num >= ePAR_NUM_OF ) return NULL;

    return (const par_cfg_t*) par_cfg_get(par_num);
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter name
*
* @param[in]    par_num  - Parameter number (enumeration)
* @return       Parameter name
*/
////////////////////////////////////////////////////////////////////////////////
const char * par_get_name(const par_num_t par_num)
{
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    if ( NULL != par_cfg )
    {
        return par_cfg->name;
    }

    return NULL;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter value range
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       Parameter min/max range
*/
////////////////////////////////////////////////////////////////////////////////
par_range_t par_get_range(const par_num_t par_num)
{
    par_range_t range = {0};
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    if ( NULL != par_cfg )
    {
        range.min = par_cfg->min;
        range.max = par_cfg->max;
    }

    return range;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter unit
*
* @param[in]    par_num  - Parameter number (enumeration)
* @return       Parameter unit
*/
////////////////////////////////////////////////////////////////////////////////
const char * par_get_unit(const par_num_t par_num)
{
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    if ( NULL != par_cfg )
    {
        return par_cfg->unit;
    }

    return NULL;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter description
*
* @param[in]    par_num  - Parameter number (enumeration)
* @return       Parameter description
*/
////////////////////////////////////////////////////////////////////////////////
const char * par_get_desc(const par_num_t par_num)
{
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    if ( NULL != par_cfg )
    {
        return par_cfg->desc;
    }

    return NULL;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter type
*
* @param[in]    par_num - Parameter number (enumeration)
* @return       Parameter data type
*/
////////////////////////////////////////////////////////////////////////////////
par_type_list_t par_get_type(const par_num_t par_num)
{
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    if ( NULL != par_cfg )
    {
        return par_cfg->type;
    }

    return ePAR_TYPE_NUM_OF;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter access (RO, RW)
*
* @param[in]    par_num  - Parameter number (enumeration)
* @return       Parameter access
*/
////////////////////////////////////////////////////////////////////////////////
par_access_t par_get_access(const par_num_t par_num)
{
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    if ( NULL != par_cfg )
    {
        return par_cfg->access;
    }

    return ePAR_ACCESS_RO;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Is parameter persistant (does it stores to NVM)
*
* @param[in]    par_num  - Parameter number (enumeration)
* @return       True if parameter persistant
*/
////////////////////////////////////////////////////////////////////////////////
bool par_is_persistant(const par_num_t par_num)
{
    const par_cfg_t * const par_cfg = par_get_config(par_num);

    if ( NULL != par_cfg )
    {
        return par_cfg->persistant;
    }

    return false;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter number (enumeration) by ID
*
* @param[in]    id          - Parameter ID
* @param[out]   p_par_num   - Pointer to parameter enumeration number
* @return       status      - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_get_num_by_id(const uint16_t id, par_num_t * const p_par_num)
{
    if ( NULL != p_par_num )
    {
        for (par_num_t par_num = 0; par_num < ePAR_NUM_OF; par_num++ )
        {
            const par_cfg_t * const par_cfg = par_get_config(par_num);

            if (( NULL != par_cfg ) && ( id == par_cfg->id ))
            {
                *p_par_num = par_num;
                return ePAR_OK;
            }
        }
    }

    return ePAR_ERROR;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Get parameter ID by number (enumeration)
*
* @param[in]    par_num - Parameter number
* @param[out]   p_id    - Pointer to parameter ID
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_get_id_by_num(const par_num_t par_num, uint16_t * const p_id)
{
    if ( NULL != p_id )
    {
        const par_cfg_t * const par_cfg = par_get_config(par_num);

        if ( NULL != par_cfg )
        {
            *p_id = par_cfg->id;
            return ePAR_OK;
        }
    }

    return ePAR_ERROR;
}

#if ( 1 == PAR_CFG_NVM_EN )
    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Set parameter value and save to NVM if value changed
    *
    * @note     Mandatory to cast input argument to appropriate type. E.g.:
    *
    * @code
    *             float32_t my_val = 1.234f;
    *             par_set( ePAR_MY_VAR, (float32_t*) &my_val );
    * @endcode
    *
    * @note     Input is parameter number (enumeration) defined in par_cfg.h and not
    *           parameter ID number!
    *
    * @param[in]    par_num - Parameter number (enumeration)
    * @param[in]    p_val   - Pointer to value
    * @return       status  - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_set_n_save(const par_num_t par_num, const void * p_val)
    {
        // NOTE: Initialized as a whole (u32) first, so the compare below sees
        //       defined bytes for the 8- and 16-bit types as well
        par_type_t old_val = { .u32 = 0U };
        par_type_t new_val = { .u32 = 0U };

        // Value before the set
        (void) par_get( par_num, &old_val );

        // Set parameter
        par_status_t status = par_set(par_num, p_val);

        // Value after the set (may be limited to [min, max])
        (void) par_get( par_num, &new_val );

        // Set without error (OK or limited) and the stored value changed -> store to NVM
        // NOTE: A limited value is stored as well, otherwise the NVM keeps the old one
        if  (   ( 0U == ( status & ePAR_STATUS_ERROR_MASK ))
            &&  ( new_val.u32 != old_val.u32 ))
        {
            status |= par_save(par_num);
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Store all parameters value to NVM
    *
    * @pre        NVM storage must be initialized first and "PAR_CFG_NVM_EN"
    *             settings must be enabled.
    *
    * @return       status - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_save_all(void)
    {
        // Check initialization
        PAR_ASSERT( true == par_is_init());
        if ( true != par_is_init()) return ePAR_ERROR_INIT;

        return par_nvm_write_all();
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Store single parameter value to NVM
    *
    * @pre        NVM storage must be initialized first and "PAR_CFG_NVM_EN"
    *             settings must be enabled.
    *
    * @param[in]    par_num - Parameter number (enumeration)
    * @return       status  - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_save(const par_num_t par_num)
    {
        // Check initialization
        PAR_ASSERT( true == par_is_init());
        if ( true != par_is_init()) return ePAR_ERROR_INIT;

        return par_nvm_write( par_num, true );
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Store single parameter value to NVM by its ID value
    *
    * @pre        NVM storage must be initialized first and "PAR_CFG_NVM_EN"
    *             settings must be enabled.
    *
    * @code
    *             // Use case
    *             // Store par from ID 10 to 32
    *             uint8_t par_id;
    *
    *             for ( par_id = 10; par_id < 32; par_id++ )
    *             {
    *                  status |= par_save_by_id( par_id )
    *             }
    *
    * @endcode
    *
    * @param[in]    par_id  - Parameter ID number
    * @return       status  - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_save_by_id(const uint16_t par_id)
    {
        par_num_t par_num = 0;

        // Check initialization
        PAR_ASSERT( true == par_is_init());
        if ( true != par_is_init()) return ePAR_ERROR_INIT;

        if ( ePAR_OK == par_get_num_by_id( par_id, &par_num ))
        {
            return par_save( par_num );
        }

        return ePAR_ERROR;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Clean all stored parameters inside NVM
    *
    * @note     This function shall be locked as it will erase complete parameter
    *           region of NVM space. Shall be used only during
    *
    * @pre      NVM storage must be initialized first and "PAR_CFG_NVM_EN"
    *           settings must be enabled.
    *
    * @return        status - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_save_clean(void)
    {
        // Check initialization
        PAR_ASSERT( true == par_is_init());
        if ( true != par_is_init()) return ePAR_ERROR_INIT;

        return par_nvm_reset_all();
    }

#endif

////////////////////////////////////////////////////////////////////////////////
/**
*        Register parameter on change callback
*
* @note     A callback object can be registered once: a second registration
*           is refused (ePAR_ERROR). par_deinit() clears the list.
*
* @param[cb]    cb      - Callback
* @return       status  - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_register_on_change_cb(const par_on_change_cb_t * const cb)
{
    par_status_t status = ePAR_OK;

    PAR_ASSERT( NULL != cb );
    PAR_ASSERT( NULL != cb->callback );
    if ( NULL == cb ) return ePAR_ERROR;
    if ( NULL == cb->callback) return ePAR_ERROR;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        par_on_change_cb_t * p_last         = gp_par_cb;
        bool                 is_registered  = ( cb == gp_par_cb );

        // Find the end of the list and check that the callback is not in it yet
        // NOTE: Registered twice, the callback would point to itself and every set of
        //       its parameter would loop forever
        while (( NULL != p_last ) && ( NULL != (*p_last->next)) && ( false == is_registered ))
        {
            p_last          = (*p_last->next);
            is_registered   = ( cb == p_last );
        }

        // Already registered -> refused, the list stays as it is
        if ( true == is_registered )
        {
            status = ePAR_ERROR;
            PAR_DBG_PRINT( "PAR: On change callback of parameter %d already registered!", cb->par_num );
            PAR_ASSERT( 0 );
        }
        else
        {
            // New end of the list
            // NOTE: Cleared, it may still point to a callback of a list before par_deinit()
            (*cb->next) = NULL;

            // First registration -> store the start of the callback linked list
            if ( NULL == p_last )
            {
                gp_par_cb = (par_on_change_cb_t*) cb;
            }
            else
            {
                (*p_last->next) = (par_on_change_cb_t*) cb;
            }
        }

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

////////////////////////////////////////////////////////////////////////////////
/**
*        Register parameter value validation function
*
* @note     A validation object can be registered once: a second registration
*           is refused (ePAR_ERROR). par_deinit() clears the list.
*
* @param[cb]    validation  - Validation
* @return       status      - Status of operation
*/
////////////////////////////////////////////////////////////////////////////////
par_status_t par_register_validation(const par_validation_t * const validation)
{
    par_status_t status = ePAR_OK;

    PAR_ASSERT( NULL != validation );
    PAR_ASSERT( NULL != validation->valid_func );
    if ( NULL == validation ) return ePAR_ERROR;
    if ( NULL == validation->valid_func) return ePAR_ERROR;

    // Get mutex
    if ( ePAR_OK == par_if_aquire_mutex())
    {
        par_validation_t *  p_last          = gp_par_validations;
        bool                is_registered   = ( validation == gp_par_validations );

        // Find the end of the list and check that the validation is not in it yet
        // NOTE: Registered twice, the validation would point to itself and every set of
        //       its parameter would loop forever
        while (( NULL != p_last ) && ( NULL != (*p_last->next)) && ( false == is_registered ))
        {
            p_last          = (*p_last->next);
            is_registered   = ( validation == p_last );
        }

        // Already registered -> refused, the list stays as it is
        if ( true == is_registered )
        {
            status = ePAR_ERROR;
            PAR_DBG_PRINT( "PAR: Validation of parameter %d already registered!", validation->par_num );
            PAR_ASSERT( 0 );
        }
        else
        {
            // New end of the list
            // NOTE: Cleared, it may still point to a validation of a list before par_deinit()
            (*validation->next) = NULL;

            // First registration -> store the start of the validation linked list
            if ( NULL == p_last )
            {
                gp_par_validations = (par_validation_t*) validation;
            }
            else
            {
                (*p_last->next) = (par_validation_t*) validation;
            }
        }

        (void) par_if_release_mutex();
    }
    else
    {
        status = ePAR_ERROR_MUTEX;
    }

    return status;
}

#if ( PAR_CFG_DEBUG_EN )

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Get status string description
    *
    * @param[in]    status  - Parameter status
    * @return       str     - Parameter status description
    */
    ////////////////////////////////////////////////////////////////////////////////
    const char * par_get_status_str(const par_status_t status)
    {
        uint8_t i = 0;
        const char * str = "N/A";

        if ( ePAR_OK == status  )
        {
            str = (const char*) gs_status[0];
        }
        else
        {
            for ( i = 0; i < 16; i++ )
            {
                if ( status & ( 1<<i ))
                {
                    str =  (const char*) gs_status[i+1];
                    break;
                }
            }
        }

        return str;
    }
#endif

////////////////////////////////////////////////////////////////////////////////
/**
* @} <!-- END GROUP -->
*/
////////////////////////////////////////////////////////////////////////////////
