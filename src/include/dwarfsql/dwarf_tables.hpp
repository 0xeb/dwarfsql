// Copyright (c) 2024-2026 Elias Bachaalany
// SPDX-License-Identifier: LicenseRef-Human-Origin-Source-1.0
//
// This file is licensed under the Human-Origin Source License v1.0.
// See LICENSE.

#pragma once

/**
 * DWARF virtual tables for SQLite
 *
 * Exposes DWARF debug information through SQLite virtual tables:
 * - compilation_units
 * - functions
 * - variables
 * - types
 * - structs
 * - struct_members
 * - enums
 * - enum_values
 * - line_info
 * - parameters
 * - local_variables
 * - base_classes
 * - calls
 * - inlined_calls
 * - namespaces
 */

#include <cstdint>
#include <xsql/database.hpp>
#include "dwarf_session.hpp"

namespace dwarfsql {

/**
 * Register all DWARF virtual tables with a database
 * @param db Database to register tables with
 * @param session DWARF session providing data
 */
void register_tables(xsql::Database& db, DwarfSession& session);

// ============================================================================
// Row structures for each table
// ============================================================================

struct CompilationUnitRow {
    int64_t id = 0;
    std::string name;
    std::string comp_dir;
    std::string producer;
    int language = 0;
    int64_t low_pc = 0;
    int64_t high_pc = 0;
};

struct FunctionRow {
    int64_t id = 0;
    int64_t cu_id = 0;
    std::string name;
    std::string linkage_name;
    int64_t low_pc = 0;
    int64_t high_pc = 0;
    std::string return_type;
    bool is_external = false;
    bool is_declaration = false;
    bool is_inline = false;
    int line = 0;
};

struct VariableRow {
    int64_t id = 0;
    int64_t cu_id = 0;
    int64_t func_id = -1;  // enclosing function; -1 (read as NULL) for globals
    std::string name;
    std::string type;
    std::string location;
    bool is_parameter = false;
    int line = 0;
};

struct TypeRow {
    int64_t id = 0;
    int64_t cu_id = 0;
    std::string name;
    int tag = 0;
    int64_t byte_size = 0;
};

struct StructRow {
    int64_t id = 0;
    int64_t cu_id = 0;
    std::string name;
    std::string kind;  // "struct", "class", "union"
    int64_t byte_size = 0;
    bool is_declaration = false;
};

struct StructMemberRow {
    int64_t id = 0;
    int64_t struct_id = 0;
    std::string name;
    std::string type;
    int64_t offset = 0;
    int bit_offset = 0;
    int bit_size = 0;
};

struct EnumRow {
    int64_t id = 0;
    int64_t cu_id = 0;
    std::string name;
    int64_t byte_size = 0;
};

struct EnumValueRow {
    int64_t id = 0;
    int64_t enum_id = 0;
    std::string name;
    int64_t value = 0;
};

struct LineInfoRow {
    int64_t address = 0;
    std::string file;
    int line = 0;
    int column = 0;
    bool is_stmt = false;
    bool basic_block = false;
    bool end_sequence = false;
};

struct ParameterRow {
    int64_t id = 0;
    int64_t func_id = 0;
    std::string name;
    std::string type;
    int index = 0;
    std::string location;
};

struct LocalVariableRow {
    int64_t id = 0;
    int64_t func_id = 0;
    std::string name;
    std::string type;
    std::string location;
    int line = 0;
    int64_t scope_low_pc = 0;
    int64_t scope_high_pc = 0;
};

struct BaseClassRow {
    int64_t derived_id = 0;
    std::string derived_name;
    int64_t base_id = 0;
    std::string base_name;
    int64_t offset = 0;
    bool is_virtual = false;
    std::string access;  // "public", "protected", "private"
};

struct CallRow {
    int64_t caller_id = 0;
    std::string caller_name;
    int64_t callee_id = 0;
    std::string callee_name;
    int64_t call_pc = 0;
    int call_line = 0;
    bool is_tail_call = false;
};

struct InlinedCallRow {
    int64_t id = 0;
    int64_t abstract_origin = 0;
    std::string name;
    int64_t caller_id = 0;
    int64_t low_pc = 0;
    int64_t high_pc = 0;
    int call_line = 0;
    int call_column = 0;
};

struct NamespaceRow {
    int64_t id = 0;
    std::string name;
    int64_t parent_id = 0;
    bool is_anonymous = false;
};

} // namespace dwarfsql
