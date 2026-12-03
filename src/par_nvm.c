// Copyright (c) 2026 Ziga Miklosic
// All Rights Reserved
// This software is under MIT licence (https://opensource.org/licenses/MIT)
////////////////////////////////////////////////////////////////////////////////
/**
*@file      par_nvm.c
*@brief     Parameter storage to non-volatile memory
*@author    Ziga Miklosic
*@email     ziga.miklosic@gmail.com
*@date      29.01.2026
*@version   V3.0.1
*/
////////////////////////////////////////////////////////////////////////////////
/**
*@addtogroup PAR_NVM
* @{ <!-- BEGIN GROUP -->
*
*     Parameter storage to non-volatile memory handling.
*
*
* @pre      NVM module shall have memory region called "Parameters".
*
*           NVM module must be initialized before calling any of following
*           functions.
*
* @brief    This module is responsible for parameter NVM object creation and
*           storage manipulation. NVM parameter object consist of it's value
*           and a CRC value for validation purposes.
*
*           Object layout: header of 4 bytes (ID 2, size 1, CRC 1) followed
*           by "size" data bytes. The data size follows the parameter type:
*           1 byte (U8, I8), 2 bytes (U16, I16), 4 bytes (U32, I32, F32),
*           capacity + 1 bytes (string text and '\0', byte array length and
*           data). Objects follow each other without gaps. When a parameter
*           changes its type or capacity, the size of its stored object does
*           not match and the whole region is rewritten.
*
*           Parameter storage is reserved in "Parameters" region of NVM. Look
*           at the nvm_cfg.h/c module for NVM region descriptions.
*
*           Parameters stored into NVM in little endianness format.
*
*           For details how parameters are handled in NVM go look at the
*           documentation.
*
* @note    RULES OF "PAR_CFG_TABLE_ID_CHECK_EN" SETTINGS:
*
*          It is normal that parameter table will change during development
*          and therefore code will detect table change between "RAM" and "NVM"
*          (detection of par table change enable/disable with
*          "PAR_CFG_TABLE_ID_CHECK_EN" setting).
*
*          But as SW is released and potential at customer, developer must not
*          change the pre-existing parameter table as it will loose all values
*          stored inside NVM. Therefore it is recommended to disable table ID
*          detection after first release of SW. Adding new parameters to pre-existing
*          table has no harm at all nor does it have any side effects.
*/
////////////////////////////////////////////////////////////////////////////////

////////////////////////////////////////////////////////////////////////////////
// Includes
////////////////////////////////////////////////////////////////////////////////
#include "par_nvm.h"
#include "../../par_cfg.h"
#include "../../par_if.h"

#if ( 1 == PAR_CFG_NVM_EN )

    #include <assert.h>
    #include <string.h>

    #include "middleware/nvm/nvm/src/nvm.h"

    /**
     *     Check NVM module compatibility
     */
    _Static_assert( 3 == NVM_VER_MAJOR, "Requires NVM module version V3.x.x!" );

    ////////////////////////////////////////////////////////////////////////////////
    // Definitions
    ////////////////////////////////////////////////////////////////////////////////

    /**
     *     Parameter signature and size in bytes
     *
     *     @note    Was 0xFF00AA55 with fixed 4 data bytes per object. Changed
     *              when the data size started to follow the parameter type:
     *              a region in the old layout fails the signature check and
     *              is rewritten.
     */
    #define PAR_NVM_SIGN                            ( 0xFF01AA55 )
    #define PAR_NVM_SIGN_SIZE                       ( 4U )

    /**
     *     Parameter header number of object size
     *
     *     Unit: byte
     */
    #define PAR_NVM_NB_OF_OBJ_SIZE                  ( 2U )

    /**
     *     Parameter CRC size
     *
     *     Unit: byte
     */
    #define PAR_NVM_CRC_SIZE                        ( 2U )

    /**
     *     Parameter configuration hash size
     *
     *     Unit: byte
     */
    #define PAR_NVM_HASH_SIZE                       ( 32U )

    /**
     *     Parameter NVM header content address start
     *
     *     @note     This is offset to reserved NVM region. For absolute address
     *             add that value to NVM start region.
     */
    #define PAR_NVM_HEAD_ADDR                       ( 0x00 )
    #define PAR_NVM_HEAD_SIGN_ADDR                  ( PAR_NVM_HEAD_ADDR )
    #define PAR_NVM_HEAD_NB_OF_OBJ_ADDR             ( PAR_NVM_HEAD_SIGN_ADDR        + PAR_NVM_SIGN_SIZE         )
    #define PAR_NVM_HEAD_CRC_ADDR                   ( PAR_NVM_HEAD_NB_OF_OBJ_ADDR   + PAR_NVM_NB_OF_OBJ_SIZE    )
    #define PAR_NVM_HEAD_HASH_ADDR                  ( PAR_NVM_HEAD_CRC_ADDR         + PAR_NVM_CRC_SIZE          )

    /**
     *     Parameters first data object start address
     *
     *     Unit: byte
     */
    #define PAR_NVM_FIRST_DATA_OBJ_ADDR             ( PAR_NVM_HEAD_HASH_ADDR + PAR_NVM_HASH_SIZE )

    /**
     *     Parameter data object header size (ID 2, size 1, CRC 1)
     *
     *     Unit: byte
     */
    #define PAR_NVM_OBJ_HEAD_SIZE                   ( 4U )

    /**
     *     Parameter data object data size
     *
     *     Unit: byte
     *
     *     @note    Scalar: size of the type (1, 2 or 4 bytes).
     *              String: capacity + 1 (text and '\0', zero padded).
     *              Byte array: capacity + 1 (length byte and data, zero padded).
     */
    #define PAR_NVM_OBJ_DATA_SIZE_SCALAR_MAX        ( 4U )
    #define PAR_NVM_OBJ_DATA_SIZE_BUF_MAX           ( PAR_CFG_STRING_BARRAY_MAX_SIZE + 1U )

    /**
     *     Attempts of an NVM read while loading the parameters
     *
     *     @note    A short disturbance on the bus (I2C) must not cost the
     *              stored values: a failed read is repeated.
     */
    #define PAR_NVM_READ_ATTEMPTS                   ( 3U )

    /**
     *     Data size of a string or byte array object must fit the 1-byte
     *     size field of the object header
     */
    _Static_assert( PAR_CFG_STRING_BARRAY_MAX_SIZE <= 254U, "PAR_CFG_STRING_BARRAY_MAX_SIZE must not exceed 254 (1-byte NVM object size)!" );

    /**
     *     Parameter NVM header object
     */
    typedef struct
    {
        uint32_t sign;      /**<Signature */
        uint16_t obj_nb;    /**<Stored data object number */
        uint16_t crc;       /**<Header CRC */
    } par_nvm_head_obj_t;

    /**
     *     Parameter NVM data object header
     *
     *     @note    Data object in NVM: header followed by "size" data bytes.
     *              Objects follow each other without gaps.
     */
    typedef struct
    {
        uint16_t    id;     /**<Parameter ID */
        uint8_t     size;   /**<Size of parameter data block */
        uint8_t     crc;    /**<CRC of parameter object */
    } par_nvm_obj_head_t;

    _Static_assert( PAR_NVM_OBJ_HEAD_SIZE == sizeof( par_nvm_obj_head_t ), "Parameter NVM object header must be 4 bytes!" );

    /**
     *     Parameter NVM LUT talbe
     */
    typedef struct
    {
        uint32_t    addr;   /**<Start address of parameter */
        uint16_t    id;     /**<ID of stored parameter */
        bool        valid;  /**<Valid entry */
    } par_nvm_lut_t;

    ////////////////////////////////////////////////////////////////////////////////
    // Variables
    ////////////////////////////////////////////////////////////////////////////////

    /**
     *      Initialization guard
     */
     static bool gb_is_init = false;

    /**
     *     Parameter NVM lut
     */
    static par_nvm_lut_t g_par_nvm_data_obj_addr[ePAR_NUM_OF] = {0};

    ////////////////////////////////////////////////////////////////////////////////
    // Function Prototypes
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_load_all(const uint16_t num_of_par);

    static par_status_t par_nvm_corrupt_signature(void);
    static par_status_t par_nvm_read_header      (par_nvm_head_obj_t * const p_head_obj);
    static par_status_t par_nvm_write_header     (const uint16_t num_of_par);
    static par_status_t par_nvm_validate_header  (uint16_t * const p_num_of_par);

    static nvm_status_t par_nvm_read    (const uint32_t addr, const uint32_t size, uint8_t * const p_data);

    static uint16_t par_nvm_calc_crc    (const uint8_t * const p_data, const uint8_t size);
    static uint8_t  par_nvm_calc_obj_crc(const par_nvm_obj_head_t * const p_head, const uint8_t * const p_data);
    static uint16_t par_nvm_get_per_par (void);

    static uint8_t      par_nvm_get_data_size       (const par_num_t par_num);
    static uint32_t     par_nvm_get_needed_size     (void);
    static void         par_nvm_get_data            (const par_num_t par_num, uint8_t * const p_data, const uint8_t size);
    static void         par_nvm_set_data            (const par_num_t par_num, uint8_t * const p_data, const uint8_t size);
    static par_status_t par_nvm_write_obj           (const par_num_t par_num, uint8_t * const p_obj);
    static par_status_t par_nvm_write_str_barray_obj(const par_num_t par_num);

    static void     par_nvm_build_new_nvm_lut(void);
    static bool     par_nvm_get_nvm_lut_addr (const uint16_t id, uint32_t * const p_addr);
    static bool     par_nvm_is_in_nvm_lut    (const uint16_t id );

    #if ( 1 == PAR_CFG_TABLE_ID_CHECK_EN )
        static par_status_t    par_nvm_erase_signature    (void);
        static par_status_t par_nvm_check_table_id    (const uint8_t * const p_table_id);
        static par_status_t par_nvm_write_table_id    (const uint8_t * const p_table_id);
    #endif

    static par_status_t par_nvm_init_nvm(void);
    static par_status_t par_nvm_sync    (void);

    ////////////////////////////////////////////////////////////////////////////////
    // Functions
    ////////////////////////////////////////////////////////////////////////////////

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Corrupt parameter signature to NVM
    *
    * @brief    Return ePAR_OK if signature corrupted OK. In case of NVM error it returns
    *             ePAR_ERROR_NVM.
    *
    * @return        status - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_corrupt_signature(void)
    {
        par_status_t status = ePAR_OK;

        if ( eNVM_OK != nvm_erase( PAR_CFG_NVM_REGION, PAR_NVM_HEAD_SIGN_ADDR, PAR_NVM_SIGN_SIZE ))
        {
            status = ePAR_ERROR_NVM;
            PAR_DBG_PRINT( "PAR_NVM: NVM error during signature corruption!" );
        }

        return status;
    }

    #if ( 1 == PAR_CFG_TABLE_ID_CHECK_EN )

        ////////////////////////////////////////////////////////////////////////////////
        /**
        *        Erase parameter signature from NVM
        *
        * @return        status     - Status of operation
        */
        ////////////////////////////////////////////////////////////////////////////////
        static par_status_t par_nvm_erase_signature(void)
        {
            par_status_t status = ePAR_OK;

            status = nvm_erase( PAR_CFG_NVM_REGION, PAR_NVM_SIGNATURE_ADDR_OFFSET, 4U );

            return status;
        }

        ////////////////////////////////////////////////////////////////////////////////
        /**
        *        Check unique parameter table ID
        *
        * @brief    This function check for parameter configuration table change while
        *             some parameters are already stored in NVM. First it read stored
        *             table ID from NVM and then compare it with current table ID (live
        *             from RAM). In case of mismatched it return error.
        *
        *             Table ID is being calculated based on hash algorithm (SHA-256).
        *
        * @param[in]    p_table_id - Pointer to reference table ID (in "RAM")
        * @return       status     - Status of operation
        */
        ////////////////////////////////////////////////////////////////////////////////
        static par_status_t par_nvm_check_table_id(const uint8_t * const p_table_id)
        {
            par_status_t status             = ePAR_OK;
            uint8_t      nvm_table_id[32]   = { 0 };

            if ( eNVM_OK != nvm_read( eNVM_REGION_EEPROM_RUN_PAR, PAR_NVM_TABLE_ID_ADDR_OFFSET, 32U, (uint8_t*) &nvm_table_id ))
            {
                status = ePAR_ERROR_NVM;
            }
            else
            {
                // Table ID is the same in "RAM" and in NVM
                if ( 0 == memcmp( &nvm_table_id, p_table_id, 32U ))
                {
                    status = ePAR_OK;
                }

                // Different table ID found
                else
                {
                    status = ePAR_ERROR;
                }
            }

            return status;
        }

        ////////////////////////////////////////////////////////////////////////////////
        /**
        *        Write unique parameter table ID to NVM
        *
        * @param[in]    p_table_id    - Pointer to reference table ID (in "RAM")
        * @return        status         - Status of operation
        */
        ////////////////////////////////////////////////////////////////////////////////
        static par_status_t par_nvm_write_table_id(const uint8_t * const p_table_id)
        {
            par_status_t status = ePAR_OK;

            if ( eNVM_OK != nvm_write( eNVM_REGION_EEPROM_RUN_PAR, PAR_NVM_TABLE_ID_ADDR_OFFSET, 32U, p_table_id ))
            {
                status = ePAR_ERROR_NVM;
            }

            return status;
        }

    #endif // 1 == PAR_CFG_TABLE_ID_CHECK_EN

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Read from the parameter NVM region, repeated on an error
    *
    * @note     Up to PAR_NVM_READ_ATTEMPTS reads: a short disturbance on the
    *           bus must not be taken for a broken NVM.
    *
    * @param[in]    addr    - Address in the parameter region
    * @param[in]    size    - Number of bytes
    * @param[out]   p_data  - Read data
    * @return       status  - Status of the last read
    */
    ////////////////////////////////////////////////////////////////////////////////
    static nvm_status_t par_nvm_read(const uint32_t addr, const uint32_t size, uint8_t * const p_data)
    {
        nvm_status_t nvm_status = nvm_read( PAR_CFG_NVM_REGION, addr, size, p_data );

        for ( uint8_t attempt = 1U; ( attempt < PAR_NVM_READ_ATTEMPTS ) && ( eNVM_OK != nvm_status ); attempt++ )
        {
            PAR_DBG_PRINT( "PAR_NVM: NVM read error at 0x%04X, attempt %d!", addr, attempt );
            nvm_status = nvm_read( PAR_CFG_NVM_REGION, addr, size, p_data );
        }

        return nvm_status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Read parameter NVM header
    *
    * @param[in]    p_head_obj    - Pointer to parameter NVM header
    * @return        status         - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_read_header(par_nvm_head_obj_t * const p_head_obj)
    {
        par_status_t status = ePAR_OK;

        PAR_ASSERT( NULL != p_head_obj );

        if ( eNVM_OK != par_nvm_read( PAR_NVM_HEAD_ADDR, sizeof( par_nvm_head_obj_t ), (uint8_t*) p_head_obj ))
        {
            status = ePAR_ERROR_NVM;
            PAR_DBG_PRINT( "PAR_NVM: NVM error during header read!" );
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Write parameter NVM header
    *
    * @param[in]    num_of_par - Number of persistent parameters that are stored in NVM
    * @return       status     - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_write_header(const uint16_t num_of_par)
    {
        par_status_t       status   = ePAR_OK;
        par_nvm_head_obj_t head_obj = {0};

        // Add number of objects
        head_obj.obj_nb = num_of_par;

        // Calculate CRC
        head_obj.crc = par_nvm_calc_crc((uint8_t*) &head_obj.obj_nb, PAR_NVM_NB_OF_OBJ_SIZE );

        // Set signature
        head_obj.sign = PAR_NVM_SIGN;

        // Write num of object and CRC
        if ( eNVM_OK != nvm_write( PAR_CFG_NVM_REGION, PAR_NVM_HEAD_ADDR, sizeof( par_nvm_head_obj_t ), (const uint8_t*) &head_obj ))
        {
            status = ePAR_ERROR_NVM;
            PAR_DBG_PRINT( "PAR_NVM: NVM error during header write!" );
        }

        PAR_DBG_PRINT( "PAR_NVM: Write NVM header with %d nb. of object", num_of_par );

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Validate parameter NVM header
    *
    * @param[out]    p_num_of_par - Pointer to number of persistent parameters that are stored in NVM
    * @return        status       - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_validate_header(uint16_t * const p_num_of_par)
    {
        par_status_t       status   = ePAR_OK;
        par_nvm_head_obj_t obj_head = { 0 };
        uint16_t           crc_calc = 0;

        // Read header
        status = par_nvm_read_header( &obj_head );

        // NVM error
        if ( ePAR_ERROR_NVM == status )
        {
            // No actions...
        }
        else
        {
            // Check for signature
            if ( PAR_NVM_SIGN == obj_head.sign )
            {
                // Calculate CRC
                crc_calc = par_nvm_calc_crc((uint8_t*) &obj_head.obj_nb, PAR_NVM_NB_OF_OBJ_SIZE );

                // Validate CRC
                if ( crc_calc == obj_head.crc )
                {
                    *p_num_of_par = obj_head.obj_nb;
                    PAR_DBG_PRINT( "PAR_NVM: HVM header OK! Nb. of stored obj: %d", obj_head.obj_nb );
                }

                // CRC corrupt
                else
                {
                    status = ePAR_ERROR_CRC;
                    PAR_DBG_PRINT( "PAR_NVM: Header CRC corrupted!" );
                }
            }
            else
            {
                status = ePAR_ERROR;
                PAR_DBG_PRINT( "PAR_NVM: Signature corrupted!" );
            }
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Calculate CRC-16
    *
    * @param[in]    p_data - Pointer to data
    * @param[in]    size   - Size of data to calc crc
    * @return       crc16  - Calculated CRC
    */
    ////////////////////////////////////////////////////////////////////////////////
    static uint16_t par_nvm_calc_crc(const uint8_t * const p_data, const uint8_t size)
    {
        const uint16_t poly  = 0x1021U;    // CRC-16-CCITT
        const uint16_t seed  = 0x1234U;    // Custom seed
              uint16_t crc16 = seed;

        // Check input
        PAR_ASSERT( NULL != p_data );
        PAR_ASSERT( size > 0 );

        for (uint8_t i = 0; i < size; i++)
        {
            crc16 = ( crc16 ^ ( p_data[i] << 8U ));

            for (uint8_t j = 0U; j < 8U; j++)
            {
                if (crc16 & 0x8000)
                {
                    crc16 = (( crc16 << 1U ) ^ poly );
                }
                else
                {
                    crc16 = ( crc16 << 1U );
                }
            }
        }

        return crc16;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Calculate parameter data object CRC
    *
    * @note     CRC over ID, size and the "size" data bytes.
    *
    * @param[in]    p_head - Pointer to data object header
    * @param[in]    p_data - Pointer to data object data
    * @return       crc16  - Calculated CRC
    */
    ////////////////////////////////////////////////////////////////////////////////
    static uint8_t par_nvm_calc_obj_crc(const par_nvm_obj_head_t * const p_head, const uint8_t * const p_data)
    {
        uint16_t crc     = 0;
        uint8_t  rtn_crc = 0;

        crc = par_nvm_calc_crc((const uint8_t*) &p_head->id, 2U );
        crc ^= par_nvm_calc_crc((const uint8_t*) &p_head->size, 1U );
        crc ^= par_nvm_calc_crc( p_data, p_head->size );
        rtn_crc = ( crc & 0xFFU );

        return rtn_crc;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Get NVM data size of a parameter
    *
    * @param[in]    par_num - Parameter number (enumeration)
    * @return       size    - Data size in bytes
    */
    ////////////////////////////////////////////////////////////////////////////////
    static uint8_t par_nvm_get_data_size(const par_num_t par_num)
    {
        uint8_t size = 0U;

        switch ( par_get_type( par_num ))
        {
            case ePAR_TYPE_U8:
            case ePAR_TYPE_I8:
                size = 1U;
                break;

            case ePAR_TYPE_U16:
            case ePAR_TYPE_I16:
                size = 2U;
                break;

            case ePAR_TYPE_U32:
            case ePAR_TYPE_I32:
            case ePAR_TYPE_F32:
                size = 4U;
                break;

            // Capacity + 1: text and '\0', or length byte and data
            case ePAR_TYPE_STR:
            case ePAR_TYPE_BARRAY:
                size = (uint8_t)( par_get_range( par_num ).max.u32 + 1U );
                break;

            case ePAR_TYPE_NUM_OF:
            default:
                PAR_ASSERT( 0 );
                break;
        }

        return size;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Get NVM size needed for all persistent parameters
    *
    * @return       size - Header and all data objects in bytes
    */
    ////////////////////////////////////////////////////////////////////////////////
    static uint32_t par_nvm_get_needed_size(void)
    {
        uint32_t size = PAR_NVM_FIRST_DATA_OBJ_ADDR;

        for ( par_num_t par_num = 0; par_num < ePAR_NUM_OF; par_num++ )
        {
            if ( true == par_get_config(par_num)->persistant )
            {
                size += ( PAR_NVM_OBJ_HEAD_SIZE + par_nvm_get_data_size( par_num ));
            }
        }

        return size;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Get parameter value as NVM object data
    *
    * @note     Scalar values are stored little endian, the low bytes of the
    *           value union. String and byte array values are copied under the
    *           parameter mutex, unused bytes stay as they are in p_data.
    *
    * @param[in]    par_num - Parameter number (enumeration)
    * @param[out]   p_data  - Pointer to object data, zero filled
    * @param[in]    size    - Object data size (par_nvm_get_data_size)
    * @return       void
    */
    ////////////////////////////////////////////////////////////////////////////////
    static void par_nvm_get_data(const par_num_t par_num, uint8_t * const p_data, const uint8_t size)
    {
        par_type_t val      = { 0 };
        size_t     arr_size = 0U;

        switch ( par_get_type( par_num ))
        {
            // Text and '\0'
            case ePAR_TYPE_STR:
                (void) par_get_string( par_num, (char*) p_data, size );
                break;

            // Length byte and data
            case ePAR_TYPE_BARRAY:
                arr_size = (size_t)( size - 1U );
                if ( ePAR_OK == par_get_barray( par_num, &p_data[1], &arr_size ))
                {
                    p_data[0] = (uint8_t) arr_size;
                }
                break;

            // Scalar, low bytes of the value union
            default:
                (void) par_get( par_num, &val );
                memcpy( p_data, &val, size );
                break;
        }
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Set parameter value from NVM object data
    *
    * @param[in]    par_num - Parameter number (enumeration)
    * @param[in]    p_data  - Pointer to object data (CRC already checked)
    * @param[in]    size    - Object data size (par_nvm_get_data_size)
    * @return       void
    */
    ////////////////////////////////////////////////////////////////////////////////
    static void par_nvm_set_data(const par_num_t par_num, uint8_t * const p_data, const uint8_t size)
    {
        par_type_t val = { 0 };

        switch ( par_get_type( par_num ))
        {
            // Text and '\0'
            // NOTE: Terminated here as well, a stored text must never run over its object
            case ePAR_TYPE_STR:
                p_data[ size - 1U ] = 0U;
                (void) par_set_string( par_num, (const char*) p_data );
                break;

            // Length byte and data, a length over capacity is refused by the setter
            case ePAR_TYPE_BARRAY:
                (void) par_set_barray( par_num, &p_data[1], p_data[0] );
                break;

            // Scalar, low bytes of the value union
            default:
                memcpy( &val, p_data, size );
                (void) par_set( par_num, &val );
                break;
        }
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Write parameter data object to NVM
    *
    * @note     Header and data go to the NVM in one write: a power loss can
    *           damage only the object being written (its CRC then fails at
    *           the next start, see par_nvm_load_all()).
    *
    * @param[in]    par_num - Parameter number (enumeration)
    * @param[in]    p_obj   - Pointer to zero filled buffer of header and object data size
    * @return       status  - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_write_obj(const par_num_t par_num, uint8_t * const p_obj)
    {
        par_status_t       status   = ePAR_OK;
        par_nvm_obj_head_t obj_head = { 0 };
        uint32_t           par_addr = 0UL;
        uint8_t * const    p_data   = &p_obj[ PAR_NVM_OBJ_HEAD_SIZE ];

        // Get parameter ID and data size
        obj_head.id   = par_get_config( par_num )->id;
        obj_head.size = par_nvm_get_data_size( par_num );

        // Get current par value
        par_nvm_get_data( par_num, p_data, obj_head.size );

        // Calculate CRC
        obj_head.crc = par_nvm_calc_obj_crc( &obj_head, p_data );

        // Header in front of the data
        memcpy( p_obj, &obj_head, PAR_NVM_OBJ_HEAD_SIZE );

        // Get address from NVM lut
        // NOTE: Not in the LUT -> nothing is written (no address to write to)
        if ( false == par_nvm_get_nvm_lut_addr( obj_head.id, &par_addr ))
        {
            status = ePAR_ERROR_NVM;
            PAR_DBG_PRINT( "PAR_NVM: Parameter ID %d not in the NVM LUT, not written!", obj_head.id );
        }

        // Write header and data to NVM in one write
        else if ( eNVM_OK != nvm_write( PAR_CFG_NVM_REGION, par_addr, PAR_NVM_OBJ_HEAD_SIZE + obj_head.size, p_obj ))
        {
            status = ePAR_ERROR_NVM;
        }
        else
        {
            // No actions...
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Write string or byte array parameter data object to NVM
    *
    * @note     Own function for the large data buffer: it is on the stack only
    *           while a string or byte array is saved, not on every scalar save
    *           (callers like the COM task have small stacks). noinline keeps
    *           the compiler from merging its frame into the caller.
    *
    * @param[in]    par_num - Parameter number (enumeration)
    * @return       status  - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static __attribute__(( noinline )) par_status_t par_nvm_write_str_barray_obj(const par_num_t par_num)
    {
        uint8_t obj[ PAR_NVM_OBJ_HEAD_SIZE + PAR_NVM_OBJ_DATA_SIZE_BUF_MAX ] = { 0 };

        return par_nvm_write_obj( par_num, obj );
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Load all parameters value from NVM
    *
    * @param[in]    num_of_par - Number of stored parameters inside NVM
    * @return       status     - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_load_all(const uint16_t num_of_par)
    {
        par_status_t       status       = ePAR_OK;
        par_num_t          par_num      = 0;
        uint16_t           i            = 0;
        uint32_t           obj_addr     = PAR_NVM_FIRST_DATA_OBJ_ADDR;
        par_nvm_obj_head_t obj_head     = {0};
        uint8_t            obj_data[ PAR_NVM_OBJ_DATA_SIZE_BUF_MAX ] = {0};
        uint8_t            crc_calc     = 0;
        uint16_t           per_par_nb   = 0;
        uint16_t           new_par_cnt  = 0;
        bool               size_changed = false;
        bool               obj_repaired = false;

        // Loop thru stored NVM object
        // NOTE: Objects follow each other, the next one starts after the data of the previous one
        for ( i = 0; i < num_of_par; i++ )
        {
            // Load parameter NVM object header
            if ( eNVM_OK != par_nvm_read( obj_addr, PAR_NVM_OBJ_HEAD_SIZE, (uint8_t*) &obj_head ))
            {
                status = ePAR_ERROR_NVM;
                break;
            }

            // Data size out of range -> object corrupted
            // NOTE: 32-bit copy, with the maximum capacity the limit is the range of the size field
            const uint32_t data_size = obj_head.size;

            if (( 0U == data_size ) || ( data_size > PAR_NVM_OBJ_DATA_SIZE_BUF_MAX ))
            {
                status = ePAR_ERROR_CRC;
                break;
            }

            // Load parameter NVM object data
            if ( eNVM_OK != par_nvm_read( obj_addr + PAR_NVM_OBJ_HEAD_SIZE, obj_head.size, obj_data ))
            {
                status = ePAR_ERROR_NVM;
                break;
            }

            // Calculate CRC
            crc_calc = par_nvm_calc_obj_crc( &obj_head, obj_data );

            // CRC OK
            if ( crc_calc == obj_head.crc )
            {
                // Is that parameter in current table
                if ( ePAR_OK == par_get_num_by_id( obj_head.id, &par_num ))
                {
                    /**
                     *     Parameter found in device and stored in NVM
                     *
                     *     Check if that parameter is still persistent!
                     */
                    if ( true == par_get_config(par_num)->persistant )
                    {
                        // Check if already in LUT
                        if ( false == par_nvm_is_in_nvm_lut( obj_head.id ))
                        {
                            // Size follows type and capacity
                            if ( obj_head.size == par_nvm_get_data_size( par_num ))
                            {
                                // Add to NVM lut
                                g_par_nvm_data_obj_addr[per_par_nb].id    = obj_head.id;
                                g_par_nvm_data_obj_addr[per_par_nb].addr  = obj_addr;
                                g_par_nvm_data_obj_addr[per_par_nb].valid = true;

                                // Set parameter
                                par_nvm_set_data( par_num, obj_data, obj_head.size );

                                // Increment current persistent parameter counter
                                per_par_nb++;
                            }

                            // Parameter changed its type or capacity -> keeps default, region is rewritten after loading
                            else
                            {
                                size_changed = true;
                            }
                        }
                    }
                }

                // Parameter not in current table
                else
                {
                    // No action...
                }

                // Next object
                obj_addr += ( PAR_NVM_OBJ_HEAD_SIZE + obj_head.size );
            }

            // CRC corrupted, ID and size still fit a stored parameter
            // NOTE: Only its data is damaged (e.g. power lost while it was written): it
            //       keeps its default, its object is written again in place and the
            //       loading goes on with the next object
            else if (   ( ePAR_OK == par_get_num_by_id( obj_head.id, &par_num ))
                    &&  ( true == par_get_config(par_num)->persistant )
                    &&  ( false == par_nvm_is_in_nvm_lut( obj_head.id ))
                    &&  ( obj_head.size == par_nvm_get_data_size( par_num )))
            {
                // Add to NVM lut
                g_par_nvm_data_obj_addr[per_par_nb].id    = obj_head.id;
                g_par_nvm_data_obj_addr[per_par_nb].addr  = obj_addr;
                g_par_nvm_data_obj_addr[per_par_nb].valid = true;
                per_par_nb++;

                // Default value back to its object
                (void) par_save( par_num );
                obj_repaired = true;

                PAR_DBG_PRINT( "PAR_NVM: Object of parameter ID %d corrupted, set to default!", obj_head.id );

                // Next object
                obj_addr += ( PAR_NVM_OBJ_HEAD_SIZE + obj_head.size );
            }

            // CRC corrupted, ID or size damaged as well -> the next object cannot be found
            // NOTE: The region is rewritten: values loaded so far stay, the rest gets its default
            else
            {
                status = ePAR_ERROR_CRC;
                break;
            }
        }

        PAR_DBG_PRINT( "PAR_NVM: Loading all persistent parameters with status: %s", par_get_status_str(status));
        PAR_DBG_PRINT( "PAR_NVM: Nb. of stored pars in NVM: %d", num_of_par );
        PAR_DBG_PRINT( "PAR_NVM: Nb. of live persistent: \t%d", par_nvm_get_per_par());

        // Parameter changed its type or capacity
        // NOTE: Its slot has the wrong size, rewrite the whole region with the
        //       loaded values (the changed parameter at its default)
        if (( ePAR_OK == status ) && ( true == size_changed ))
        {
            status |= par_nvm_reset_all();
            status |= ePAR_WAR_NVM_REWRITTEN;

            PAR_DBG_PRINT( "PAR_NVM: Parameter size changed, NVM region rewritten!" );
        }

        // Find new persistent parameter
        else if ( ePAR_OK == status )
        {
            for ( i = 0; i < ePAR_NUM_OF; i++ )
            {
                const par_cfg_t * const par_cfg = par_get_config(i);

                if ( true == par_cfg->persistant )
                {
                    if ( false == par_nvm_is_in_nvm_lut( par_cfg->id ))
                    {
                        // Is persistant and not jet in NVM lut -> Add to LUT, after the last object
                        g_par_nvm_data_obj_addr[per_par_nb].id    = par_cfg->id;
                        g_par_nvm_data_obj_addr[per_par_nb].addr  = obj_addr;
                        g_par_nvm_data_obj_addr[per_par_nb].valid = true;

                        // Write new par to NVM
                        par_save( i );

                        obj_addr += ( PAR_NVM_OBJ_HEAD_SIZE + par_nvm_get_data_size( i ));
                        per_par_nb++;
                        new_par_cnt++;
                    }
                }
            }

            // If there is a new persistent parameter change HVM header
            if ( new_par_cnt > 0 )
            {
                // Add additional new persistent parameters number to existing one!
                // NOTE: In general obj number will only rise!
                status |= par_nvm_write_header( num_of_par + new_par_cnt );

                // Sync NVM
                status |= par_nvm_sync();

                #if ( PAR_CFG_DEBUG_EN )
                    PAR_DBG_PRINT( "PAR_NVM: Added %d new parameters to NVM LUT table!", new_par_cnt );
                #endif
            }
        }
        else
        {
            // No actions...
        }

        // Some objects were corrupted and set to default
        // NOTE: Only without an error, par_nvm_init() compares the error status as a whole
        if (( ePAR_OK == status ) && ( true == obj_repaired ))
        {
            status |= ePAR_WAR_SET_TO_DEF;
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Get total number of persistent parameters
    *
    * @return    num_of_per_par - Number of persistent parameters
    */
    ////////////////////////////////////////////////////////////////////////////////
    static uint16_t par_nvm_get_per_par(void)
    {
        uint16_t num_of_per_par = 0U;

        for ( par_num_t par_num = 0; par_num < ePAR_NUM_OF; par_num++ )
        {
            if ( true == par_get_config(par_num)->persistant )
            {
                num_of_per_par++;
            }
        }

        return num_of_per_par;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Build new parameter NVM LUT table
    *
    * @return    void
    */
    ////////////////////////////////////////////////////////////////////////////////
    static void par_nvm_build_new_nvm_lut(void)
    {
        uint16_t per_par_nb = 0U;
        uint32_t obj_addr   = PAR_NVM_FIRST_DATA_OBJ_ADDR;

        // Start from an empty LUT
        // NOTE: Entries of an earlier (partial) load must not stay valid
        memset( g_par_nvm_data_obj_addr, 0, sizeof( g_par_nvm_data_obj_addr ));

        // Loop thru all parameters
        for ( par_num_t par_num = 0; par_num < ePAR_NUM_OF; par_num++ )
        {
            const par_cfg_t * const par_cfg = par_get_config( par_num );

            if ( true == par_cfg->persistant )
            {
                // Build consecutive address space
                // NOTE: Object size is header and the data size of the parameter type
                g_par_nvm_data_obj_addr[per_par_nb].addr = obj_addr;
                obj_addr += ( PAR_NVM_OBJ_HEAD_SIZE + par_nvm_get_data_size( par_num ));

                // Store parameter ID
                g_par_nvm_data_obj_addr[per_par_nb].id    = par_cfg->id;
                g_par_nvm_data_obj_addr[per_par_nb].valid = true;

                // Next persistent parameter
                per_par_nb++;
            }
        }
        
        // Show NVM LUT table
        par_nvm_print_nvm_lut();
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Get parameter NVM object start address based on its ID
    *
    * @note     Only valid entries count: an unused entry is ID 0 at address
    *           0, and address 0 is the header. A parameter that is not in the
    *           LUT (e.g. after a failed load) is not found, so its object is
    *           never written over the header.
    *
    * @param[in]    id       - Parameter ID
    * @param[out]   p_addr   - NVM address of object with ID
    * @return       is_found - True if the parameter is in the NVM LUT
    */
    ////////////////////////////////////////////////////////////////////////////////
    static bool par_nvm_get_nvm_lut_addr(const uint16_t id, uint32_t * const p_addr)
    {
        bool is_found = false;

        for ( par_num_t par_num = 0; ( par_num < ePAR_NUM_OF ) && ( false == is_found ); par_num++ )
        {
            if  (   ( true == g_par_nvm_data_obj_addr[par_num].valid )
                &&  ( id == g_par_nvm_data_obj_addr[par_num].id ))
            {
                *p_addr  = g_par_nvm_data_obj_addr[par_num].addr;
                is_found = true;
            }
        }

        return is_found;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Check if parameter is in NVM LUT
    *
    * @param[in]    id        - Parameter ID
    * @return       is_in_lut - Flag that indicated if object is in NVM lut
    */
    ////////////////////////////////////////////////////////////////////////////////
    static bool par_nvm_is_in_nvm_lut(const uint16_t id )
    {
        for ( par_num_t par_num = 0; par_num < ePAR_NUM_OF; par_num++ )
        {
            if  (   ( id == g_par_nvm_data_obj_addr[par_num].id )
                &&  ( true == g_par_nvm_data_obj_addr[par_num].valid ))
            {
                return true;
            }
        }

        return false;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Initialize NVM module
    *
    * @return        status - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_init_nvm(void)
    {
        par_status_t status = ePAR_OK;
        
        // NVM is not jet init
        if ( false == nvm_is_init())
        {
            // Init NVM
            if ( eNVM_OK != nvm_init())
            {
                status = ePAR_ERROR_INIT;
                PAR_DBG_PRINT( "PAR_NVM: NVM module init error!" );  
            }
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Sync NVM module
    *
    * @return        status - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    static par_status_t par_nvm_sync(void)
    {
        par_status_t status = ePAR_OK;

        if ( eNVM_OK != nvm_sync( PAR_CFG_NVM_REGION ))
        {
            status = ePAR_ERROR_NVM;
        }

        return status;       
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    * @} <!-- END GROUP -->
    */
    ////////////////////////////////////////////////////////////////////////////////

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *@addtogroup API_PAR_NVM_FUNCTIONS
    * @{ <!-- BEGIN GROUP -->
    *
    *     Following functions are part of Device Parameter NVM manipulation API.
    */
    ////////////////////////////////////////////////////////////////////////////////

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Initialize parameter NVM handling
    *
    * @brief    Based on settings in "par_cfg.h" initialisation phase is done.
    *           Settings such as "PAR_CFG_TABLE_ID_CHECK_EN" will affect checking
    *           for table ID.
    *
    * @return    status - Status of initialisation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_nvm_init(void)
    {
        par_status_t status     = ePAR_OK;
        uint16_t     obj_nb     = 0U;
        uint16_t     per_par_nb = 0U;

        // Init NVM module
        status = par_nvm_init_nvm();

        // NVM driver init OK
        if ( ePAR_OK == status )
        {
            // Par NVM module init
            gb_is_init = true;

            // Get number of persistent parameters
            per_par_nb = par_nvm_get_per_par();

            // All persistent parameters must fit the NVM region
            if ( par_nvm_get_needed_size() > nvm_get_region_size( PAR_CFG_NVM_REGION ))
            {
                status = ePAR_ERROR_INIT;
                PAR_DBG_PRINT( "PAR_NVM: Persistent parameters need %d bytes, NVM region has %d bytes!", par_nvm_get_needed_size(), nvm_get_region_size( PAR_CFG_NVM_REGION ));
                PAR_ASSERT( 0 );
            }

            // At least one persistent parameter
            else if ( per_par_nb > 0 )
            {
                // Validate header
                status = par_nvm_validate_header( &obj_nb );

                // NVM header OK
                if ( ePAR_OK == status )
                {
                    // Check hash
                    #if ( PAR_CFG_TABLE_ID_CHECK_EN )
                        // TODO: ...
                    #endif

                    // Load all parameters
                    status = par_nvm_load_all( obj_nb );

                    // Load CRC error
                    if ( ePAR_ERROR_CRC == status )
                    {
                        status = par_nvm_reset_all();
                        status |= ( ePAR_WAR_SET_TO_DEF | ePAR_WAR_NVM_REWRITTEN );
                    }

                    // NVM error
                    else if ( ePAR_ERROR_NVM == status )
                    {
                        /**
                         * @note    Set all parameters to default as it might happend
                         *          that some of the parameters will be loaded from
                         *          NVM and some will have default values.
                         *
                         *          System might behave unexpectedly if having some
                         *          default and some modified parameter values!
                         *
                         * @note    The NVM LUT holds only the objects read before the
                         *          error, so the region is rewritten (defaults, new LUT):
                         *          afterwards every parameter has its place again. A
                         *          region that cannot be written stays an NVM error.
                         */
                        par_set_all_to_default();
                        status = par_nvm_reset_all();
                        status |= ( ePAR_WAR_SET_TO_DEF | ePAR_WAR_NVM_REWRITTEN );
                    }
                    else
                    {
                        // No actions...
                    }
                }

                //      Signature NOT OK
                // OR   Header CRC corrupted
                else if (   ( ePAR_ERROR == status )
                        ||  ( ePAR_ERROR_CRC == status ))
                {
                    status = par_nvm_reset_all();
                    status |= ( ePAR_WAR_SET_TO_DEF | ePAR_WAR_NVM_REWRITTEN );
                }

                // NVM error reading the header (also after the repeated reads)
                // NOTE: Without a LUT no parameter could be saved, rewrite the region with the defaults
                else
                {
                    par_set_all_to_default();
                    status = par_nvm_reset_all();
                    status |= ( ePAR_WAR_SET_TO_DEF | ePAR_WAR_NVM_REWRITTEN );
                }
            }

            // No persistent parameters
            else
            {
                status |= ePAR_WAR_NO_PERSISTANT;
                PAR_DBG_PRINT( "PAR_NVM: No persistent parameters... Nothing to do..." );
            }
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        De-Initialize parameter NVM handling
    *
    * @return    status - Status of de-init
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_nvm_deinit(void)
    {
        par_status_t status = ePAR_OK;

        if ( true == gb_is_init )
        {
            if ( eNVM_OK != nvm_deinit())
            {
                status = ePAR_ERROR;
            }
        }
        else
        {
            status = ePAR_ERROR;
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Store parameter value to NVM
    *
    * @note     Sync has only effect when using EEPROM emulated NVM feature! When
    *           using Flash end memory device.
    *
    * @note     In case of using Flash end memory for storing parameters take special
    *           care when enabling sync (nvm_sync=true). At each sync data from RAM
    *           is copied to FLASH.
    *
    * @param[in]    par_num  - Parameter enumeration number
    * @param[in]    nvm_sync - Perform NVM sync after parameter write
    * @return       status   - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_nvm_write(const par_num_t par_num, const bool nvm_sync)
    {
        par_status_t status = ePAR_OK;

        PAR_ASSERT( true == gb_is_init );
        PAR_ASSERT( par_num < ePAR_NUM_OF );

        if ( true == gb_is_init )
        {
            if ( par_num < ePAR_NUM_OF )
            {
                // Get configuration
                const par_cfg_t * const par_cfg = par_get_config( par_num );

                // Is that parameter persistent
                if ( true == par_cfg->persistant )
                {
                    // String and byte array -> large data buffer in own stack frame
                    if (    ( ePAR_TYPE_STR == par_cfg->type )
                        ||  ( ePAR_TYPE_BARRAY == par_cfg->type ))
                    {
                        status |= par_nvm_write_str_barray_obj( par_num );
                    }

                    // Scalar
                    else
                    {
                        uint8_t obj[ PAR_NVM_OBJ_HEAD_SIZE + PAR_NVM_OBJ_DATA_SIZE_SCALAR_MAX ] = { 0 };

                        status |= par_nvm_write_obj( par_num, obj );
                    }

                    // Sync NVM
                    if ( true == nvm_sync )
                    {
                        status |= par_nvm_sync();
                    }
                }
                else
                {
                    status = ePAR_ERROR;
                }
            }
            else
            {
                status = ePAR_ERROR;
            }
        }
        else
        {
            status = ePAR_ERROR_INIT;
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Store all parameter value to NVM
    *
    * @return        status     - Status of operation
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_nvm_write_all(void)
    {
        par_status_t status = ePAR_OK;

        PAR_ASSERT( true == gb_is_init );

        if ( true == gb_is_init )
        {
            // Corrupt header (enter critical)
            status |= par_nvm_corrupt_signature();

            // Got thru all parameters
            for ( par_num_t par_num = 0U; par_num < ePAR_NUM_OF; par_num++ )
            {
                // Store only persistant one
                if ( true == par_is_persistant( par_num ))
                {
                    // Sync will be done later
                    status |= par_nvm_write( par_num, false );
                }
            }

            // Re-write header (exit critical)
            status |= par_nvm_write_header( par_nvm_get_per_par());

            // Sync NVM
            status |= par_nvm_sync();

            PAR_DBG_PRINT( "PAR_NVM: Storing all to NVM status: %s", par_get_status_str(status));
        }
        else
        {
            status = ePAR_ERROR_INIT;
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Reset total section of parameters NVM
    *
    * @brief    This function completely re-write whole NVM section.
    *
    *             It first corrupt signature in order to raise "working in progress"
    *             flag.
    *
    * @return    num_of_per_par - Number of persistent parameters
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_nvm_reset_all(void)
    {
        par_status_t status = ePAR_OK;

        PAR_ASSERT( true == gb_is_init );

        if ( true == gb_is_init )
        {
            // Build new NVM lut
            par_nvm_build_new_nvm_lut();

            // Write all data object
            status |= par_nvm_write_all();
        }
        else
        {
            status = ePAR_ERROR_INIT;
        }

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    *        Print parameter NVM table
    *
    * @note        Only for debugging purposes
    *
    * @return    void
    */
    ////////////////////////////////////////////////////////////////////////////////
    par_status_t par_nvm_print_nvm_lut(void)
    {
        par_status_t status = ePAR_OK;

        #if ( PAR_CFG_DEBUG_EN )
            PAR_DBG_PRINT( "PAR_NVM: Parameter NVM look-up table:" );
            PAR_DBG_PRINT( " %s\t%s\t%s\t\t%s", "#", "ID", "Addr", "Valid" );
            PAR_DBG_PRINT( "===============================" );

            for ( par_num_t par_num = 0; par_num < ePAR_NUM_OF; par_num++ )
            {
                PAR_DBG_PRINT( " %d\t%d\t0x%04X\t%d", par_num,     g_par_nvm_data_obj_addr[par_num].id,
                                                                g_par_nvm_data_obj_addr[par_num].addr,
                                                                g_par_nvm_data_obj_addr[par_num].valid );
                PAR_DBG_PRINT( "-----------------------------" );
            }
        #endif

        return status;
    }

    ////////////////////////////////////////////////////////////////////////////////
    /**
    * @} <!-- END GROUP -->
    */
    ////////////////////////////////////////////////////////////////////////////////

#endif // 1 == PAR_CFG_NVM_EN
