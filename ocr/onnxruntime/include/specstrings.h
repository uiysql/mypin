// Minimal SAL2 macro shim for MinGW.
// onnxruntime_c_api.h does `#include <specstrings.h>` on _WIN32; MinGW has no
// MSVC sal.h/specstrings.h, so we provide no-op definitions of the macros the
// header actually uses. Guarded to avoid clashing with any system definition.
#pragma once

#ifndef _In_
#define _In_
#define _In_z_
#define _In_opt_
#define _In_opt_z_
#define _In_reads_(x)
#define _In_reads_bytes_(x)
#define _In_reads_bytes_opt_(x)
#define _In_reads_or_z_(x)
#define _In_reads_z_(x)
#define _In_range_(x, y)
#define _In_count_(x)
#define _In_bytecount_(x)
#endif

#ifndef _Out_
#define _Out_
#define _Out_z_
#define _Out_opt_
#define _Out_writes_(x)
#define _Out_writes_all_(x)
#define _Out_writes_bytes_(x)
#define _Out_writes_bytes_all_(x)
#define _Out_writes_bytes_to_(x, y)
#define _Out_writes_to_(x, y)
#define _Out_writes_or_z_(x)
#define _Out_writes_z_(x)
#define _Out_cap_(x)
#define _Out_bytecap_(x)
#endif

#ifndef _Inout_
#define _Inout_
#define _Inout_opt_
#define _Inout_z_
#define _Inout_updates_(x)
#define _Inout_updates_all_(x)
#define _Inout_updates_bytes_(x)
#define _Inout_updates_bytes_all_(x)
#define _Inout_updates_z_(x)
#define _Inout_cap_(x)
#define _Inout_bytecap_(x)
#endif

#ifndef _Outptr_
#define _Outptr_
#define _Outptr_opt_
#define _Outptr_result_maybenull_
#define _Outptr_result_buffer_(x)
#define _Outptr_result_buffer_maybenull_(x)
#define _Outptr_result_z_
#endif

#ifndef _Ret_
#define _Ret_maybenull_
#define _Ret_notnull_
#define _Ret_writes_(x)
#define _Ret_writes_bytes_(x)
#define _Ret_writes_z_(x)
#define _Ret_writes_maybenull_(x)
#endif

#ifndef _Frees_ptr_opt_
#define _Frees_ptr_opt_
#endif

#ifndef _Check_return_
#define _Check_return_
#endif

#ifndef _Success_
#define _Success_(x)
#define _Return_type_success_(x)
#endif

#ifndef _Deref_out_
#define _Deref_out_
#define _Deref_in_
#define _Deref_inout_
#define _Deref_out_opt_
#endif

#ifndef _When_
#define _When_(x, y)
#define _At_(x, y)
#define _Pre_
#define _Post_
#endif

#ifndef _Printf_format_string_
#define _Printf_format_string_
#define _Format_string_
#endif
