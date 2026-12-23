// Copyright (c) 2024-2026 Elias Bachaalany
// SPDX-License-Identifier: LicenseRef-Human-Origin-Source-1.0
//
// This file is licensed under the Human-Origin Source License v1.0.
// See LICENSE.

/**
 * dwarf_session.cpp - DWARF session implementation using libdwarf
 *
 * Provides access to DWARF debug information in ELF and Mach-O binaries.
 * Uses libdwarf for parsing and traversal.
 */

#include <dwarfsql/dwarf_session.hpp>

#include <cstring>
#include <unordered_map>
#include <algorithm>

#ifdef DWARFSQL_HAS_LIBDWARF
#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include <libdwarf.h>
#include <dwarf.h>
#endif

namespace dwarfsql {

// ============================================================================
// Helper functions (internal)
// ============================================================================

#ifdef DWARFSQL_HAS_LIBDWARF

namespace {

// Get string attribute from DIE
std::string get_die_string(Dwarf_Debug dbg, Dwarf_Die die, Dwarf_Half attr) {
    Dwarf_Attribute at;
    Dwarf_Error err = nullptr;

    if (dwarf_attr(die, attr, &at, &err) != DW_DLV_OK) {
        return "";
    }

    char* str = nullptr;
    if (dwarf_formstring(at, &str, &err) != DW_DLV_OK) {
        dwarf_dealloc_attribute(at);
        return "";
    }

    std::string result(str);
    dwarf_dealloc_attribute(at);
    return result;
}

// Get unsigned attribute from DIE
uint64_t get_die_unsigned(Dwarf_Debug dbg, Dwarf_Die die, Dwarf_Half attr, uint64_t default_val = 0) {
    Dwarf_Attribute at;
    Dwarf_Error err = nullptr;

    if (dwarf_attr(die, attr, &at, &err) != DW_DLV_OK) {
        return default_val;
    }

    Dwarf_Unsigned val;
    if (dwarf_formudata(at, &val, &err) != DW_DLV_OK) {
        // Try as address
        Dwarf_Addr addr;
        if (dwarf_formaddr(at, &addr, &err) != DW_DLV_OK) {
            dwarf_dealloc_attribute(at);
            return default_val;
        }
        dwarf_dealloc_attribute(at);
        return addr;
    }

    dwarf_dealloc_attribute(at);
    return val;
}

// Get signed attribute from DIE
int64_t get_die_signed(Dwarf_Debug dbg, Dwarf_Die die, Dwarf_Half attr, int64_t default_val = -1) {
    Dwarf_Attribute at;
    Dwarf_Error err = nullptr;

    if (dwarf_attr(die, attr, &at, &err) != DW_DLV_OK) {
        return default_val;
    }

    Dwarf_Signed val;
    if (dwarf_formsdata(at, &val, &err) != DW_DLV_OK) {
        // Try unsigned
        Dwarf_Unsigned uval;
        if (dwarf_formudata(at, &uval, &err) != DW_DLV_OK) {
            dwarf_dealloc_attribute(at);
            return default_val;
        }
        dwarf_dealloc_attribute(at);
        return static_cast<int64_t>(uval);
    }

    dwarf_dealloc_attribute(at);
    return val;
}

// Check if DIE has attribute
bool has_die_attr(Dwarf_Die die, Dwarf_Half attr) {
    Dwarf_Bool has_attr = 0;
    Dwarf_Error err = nullptr;
    if (dwarf_hasattr(die, attr, &has_attr, &err) != DW_DLV_OK) {
        return false;
    }
    return has_attr != 0;
}

// Get flag attribute from DIE
bool get_die_flag(Dwarf_Die die, Dwarf_Half attr) {
    Dwarf_Bool flag = 0;
    Dwarf_Error err = nullptr;

    Dwarf_Attribute at;
    if (dwarf_attr(die, attr, &at, &err) != DW_DLV_OK) {
        return false;
    }

    if (dwarf_formflag(at, &flag, &err) != DW_DLV_OK) {
        dwarf_dealloc_attribute(at);
        return false;
    }

    dwarf_dealloc_attribute(at);
    return flag != 0;
}

// Get DIE offset
uint64_t get_die_offset(Dwarf_Die die) {
    Dwarf_Off off;
    Dwarf_Error err = nullptr;
    if (dwarf_dieoffset(die, &off, &err) != DW_DLV_OK) {
        return 0;
    }
    return off;
}

// Get DIE tag
int get_die_tag(Dwarf_Die die) {
    Dwarf_Half tag;
    Dwarf_Error err = nullptr;
    if (dwarf_tag(die, &tag, &err) != DW_DLV_OK) {
        return 0;
    }
    return tag;
}

// Get referenced DIE offset (for DW_AT_type, DW_AT_abstract_origin, etc.)
uint64_t get_die_ref(Dwarf_Debug dbg, Dwarf_Die die, Dwarf_Half attr) {
    Dwarf_Attribute at;
    Dwarf_Error err = nullptr;

    if (dwarf_attr(die, attr, &at, &err) != DW_DLV_OK) {
        return 0;
    }

    Dwarf_Off off;
    // Consumers resolve these with dwarf_offdie_b(), which needs a section
    // offset. A CU-relative offset can identify an unrelated DIE in another CU.
    if (dwarf_global_formref(at, &off, &err) != DW_DLV_OK) {
        dwarf_dealloc_attribute(at);
        return 0;
    }

    dwarf_dealloc_attribute(at);
    return off;
}

// Get high_pc considering both forms (address and offset from low_pc)
uint64_t get_high_pc(Dwarf_Debug dbg, Dwarf_Die die, uint64_t low_pc) {
    Dwarf_Attribute at;
    Dwarf_Error err = nullptr;

    if (dwarf_attr(die, DW_AT_high_pc, &at, &err) != DW_DLV_OK) {
        return 0;
    }

    Dwarf_Half form;
    if (dwarf_whatform(at, &form, &err) != DW_DLV_OK) {
        dwarf_dealloc_attribute(at);
        return 0;
    }

    uint64_t result = 0;

    // Check if it's an address or a constant (offset)
    if (form == DW_FORM_addr) {
        Dwarf_Addr addr;
        if (dwarf_formaddr(at, &addr, &err) == DW_DLV_OK) {
            result = addr;
        }
    } else {
        // It's a constant offset from low_pc
        Dwarf_Unsigned val;
        if (dwarf_formudata(at, &val, &err) == DW_DLV_OK) {
            result = low_pc + val;
        }
    }

    dwarf_dealloc_attribute(at);
    return result;
}

// Get location expression as string
std::string get_location_string(Dwarf_Debug dbg, Dwarf_Die die, Dwarf_Half attr) {
    Dwarf_Attribute at;
    Dwarf_Error err = nullptr;

    if (dwarf_attr(die, attr, &at, &err) != DW_DLV_OK) {
        return "";
    }

    Dwarf_Half form;
    if (dwarf_whatform(at, &form, &err) != DW_DLV_OK) {
        dwarf_dealloc_attribute(at);
        return "";
    }

    std::string result;

    // Handle exprloc form
    if (form == DW_FORM_exprloc || form == DW_FORM_block1 ||
        form == DW_FORM_block2 || form == DW_FORM_block4 || form == DW_FORM_block) {
        Dwarf_Unsigned len;
        Dwarf_Ptr block;
        if (dwarf_formexprloc(at, &len, &block, &err) == DW_DLV_OK) {
            // Convert to hex string for now
            const uint8_t* data = static_cast<const uint8_t*>(block);
            char buf[8];
            for (Dwarf_Unsigned i = 0; i < len && i < 32; ++i) {
                snprintf(buf, sizeof(buf), "%02x", data[i]);
                result += buf;
            }
            if (len > 32) {
                result += "...";
            }
        }
    } else if (form == DW_FORM_sec_offset) {
        // Location list - just indicate it exists
        result = "[loclist]";
    }

    dwarf_dealloc_attribute(at);
    return result;
}

// Get type name by following DW_AT_type reference
std::string get_type_name(Dwarf_Debug dbg, Dwarf_Die die) {
    uint64_t type_off = get_die_ref(dbg, die, DW_AT_type);
    if (type_off == 0) {
        return "void";
    }

    Dwarf_Die type_die;
    Dwarf_Bool is_info = true;
    Dwarf_Error err = nullptr;

    if (dwarf_offdie_b(dbg, type_off, is_info, &type_die, &err) != DW_DLV_OK) {
        return "<unknown>";
    }

    std::string name = get_die_string(dbg, type_die, DW_AT_name);
    int tag = get_die_tag(type_die);

    // Handle modifiers
    std::string prefix, suffix;
    while (name.empty()) {
        switch (tag) {
            case DW_TAG_pointer_type:
                suffix = "*" + suffix;
                break;
            case DW_TAG_reference_type:
                suffix = "&" + suffix;
                break;
            case DW_TAG_rvalue_reference_type:
                suffix = "&&" + suffix;
                break;
            case DW_TAG_const_type:
                prefix = "const " + prefix;
                break;
            case DW_TAG_volatile_type:
                prefix = "volatile " + prefix;
                break;
            case DW_TAG_restrict_type:
                prefix = "restrict " + prefix;
                break;
            case DW_TAG_array_type:
                suffix = "[]" + suffix;
                break;
            default:
                dwarf_dealloc_die(type_die);
                return prefix + "<anonymous>" + suffix;
        }

        // Follow the chain
        type_off = get_die_ref(dbg, type_die, DW_AT_type);
        dwarf_dealloc_die(type_die);

        if (type_off == 0) {
            return prefix + "void" + suffix;
        }

        if (dwarf_offdie_b(dbg, type_off, is_info, &type_die, &err) != DW_DLV_OK) {
            return prefix + "<unknown>" + suffix;
        }

        name = get_die_string(dbg, type_die, DW_AT_name);
        tag = get_die_tag(type_die);
    }

    dwarf_dealloc_die(type_die);
    return prefix + name + suffix;
}

// Access specifier to string
std::string access_to_string(int access) {
    switch (access) {
        case DW_ACCESS_public: return "public";
        case DW_ACCESS_protected: return "protected";
        case DW_ACCESS_private: return "private";
        default: return "private";  // C++ default
    }
}

// Recursive DIE traversal helper
void traverse_die(Dwarf_Debug dbg, Dwarf_Die die, int depth,
                  std::function<void(Dwarf_Die, int)> callback) {
    callback(die, depth);

    Dwarf_Die child;
    Dwarf_Error err = nullptr;

    if (dwarf_child(die, &child, &err) == DW_DLV_OK) {
        traverse_die(dbg, child, depth + 1, callback);

        Dwarf_Die sibling;
        while (dwarf_siblingof_b(dbg, child, true, &sibling, &err) == DW_DLV_OK) {
            dwarf_dealloc_die(child);
            child = sibling;
            traverse_die(dbg, child, depth + 1, callback);
        }
        dwarf_dealloc_die(child);
    }
}

// One DIE on the path from the CU root down to the DIE being visited.
struct DieAncestor {
    int tag = 0;
    uint64_t offset = 0;
    uint64_t low_pc = 0;   // set for subprograms and lexical blocks
    uint64_t high_pc = 0;
};

using DiePath = std::vector<DieAncestor>;

// Traversal that hands the callback the DIE's ancestors (CU root first, parent
// last). Ownership questions (which function, which scope, which parent tag)
// are answered from the path, so they cannot leak from one subtree into the
// next the way a "last subprogram seen" variable does.
void traverse_die_path(Dwarf_Debug dbg, Dwarf_Die die, int depth, DiePath& path,
                       const std::function<void(Dwarf_Die, int, const DiePath&)>& callback) {
    callback(die, depth, path);

    Dwarf_Die child;
    Dwarf_Error err = nullptr;
    if (dwarf_child(die, &child, &err) != DW_DLV_OK) return;

    DieAncestor self;
    self.tag = get_die_tag(die);
    self.offset = get_die_offset(die);
    if (self.tag == DW_TAG_subprogram || self.tag == DW_TAG_lexical_block) {
        self.low_pc = get_die_unsigned(dbg, die, DW_AT_low_pc, 0);
        self.high_pc = get_high_pc(dbg, die, self.low_pc);
    }
    path.push_back(self);

    traverse_die_path(dbg, child, depth + 1, path, callback);
    Dwarf_Die sibling;
    while (dwarf_siblingof_b(dbg, child, true, &sibling, &err) == DW_DLV_OK) {
        dwarf_dealloc_die(child);
        child = sibling;
        traverse_die_path(dbg, child, depth + 1, path, callback);
    }
    dwarf_dealloc_die(child);
    path.pop_back();
}

void traverse_die_path(Dwarf_Debug dbg, Dwarf_Die cu_die,
                       const std::function<void(Dwarf_Die, int, const DiePath&)>& callback) {
    DiePath path;
    traverse_die_path(dbg, cu_die, 0, path, callback);
}

// Nearest enclosing DW_TAG_subprogram, or nullptr for CU-level and type-member DIEs.
const DieAncestor* enclosing_function(const DiePath& path) {
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        if (it->tag == DW_TAG_subprogram) return &*it;
    }
    return nullptr;
}

// Innermost subprogram or lexical block with a PC range: the range a local
// variable lives in. A block without low_pc/high_pc (GCC 15 emits some) says
// nothing about addresses, so the search continues outward.
const DieAncestor* innermost_scope(const DiePath& path) {
    for (auto it = path.rbegin(); it != path.rend(); ++it) {
        if ((it->tag == DW_TAG_subprogram || it->tag == DW_TAG_lexical_block) &&
            it->high_pc > it->low_pc) {
            return &*it;
        }
    }
    return nullptr;
}

int parent_tag(const DiePath& path) {
    return path.empty() ? 0 : path.back().tag;
}

// DW_AT_name of the DIE at a .debug_info offset ("" when absent).
std::string get_die_name_at(Dwarf_Debug dbg, uint64_t offset) {
    Dwarf_Die die;
    Dwarf_Error err = nullptr;
    if (dwarf_offdie_b(dbg, offset, true, &die, &err) != DW_DLV_OK) return "";
    std::string name = get_die_string(dbg, die, DW_AT_name);
    dwarf_dealloc_die(die);
    return name;
}

} // anonymous namespace

#endif // DWARFSQL_HAS_LIBDWARF

// ============================================================================
// DwarfSession implementation
// ============================================================================

DwarfSession::~DwarfSession() {
    close();
}

DwarfSession::DwarfSession(DwarfSession&& other) noexcept
    : dbg_(other.dbg_)
    , fd_(other.fd_)
    , is_open_(other.is_open_)
    , path_(std::move(other.path_))
    , last_error_(std::move(other.last_error_))
{
    other.dbg_ = nullptr;
    other.fd_ = -1;
    other.is_open_ = false;
}

DwarfSession& DwarfSession::operator=(DwarfSession&& other) noexcept {
    if (this != &other) {
        close();
        dbg_ = other.dbg_;
        fd_ = other.fd_;
        is_open_ = other.is_open_;
        path_ = std::move(other.path_);
        last_error_ = std::move(other.last_error_);
        other.dbg_ = nullptr;
        other.fd_ = -1;
        other.is_open_ = false;
    }
    return *this;
}

bool DwarfSession::open(const std::string& path) {
#ifdef DWARFSQL_HAS_LIBDWARF
    close();

    fd_ = ::open(path.c_str(), O_RDONLY);
    if (fd_ < 0) {
        last_error_ = "Failed to open file: " + path;
        return false;
    }

    Dwarf_Error err = nullptr;
    unsigned int group_number = DW_GROUPNUMBER_ANY;

#ifdef DW_DLC_READ
    int res = dwarf_init_b(fd_, DW_DLC_READ, group_number, nullptr, nullptr, &dbg_, &err);
#else
    int res = dwarf_init_b(fd_, group_number, nullptr, nullptr, &dbg_, &err);
#endif

    if (res == DW_DLV_NO_ENTRY) {
        last_error_ = "No DWARF debug info found in: " + path;
        ::close(fd_);
        fd_ = -1;
        return false;
    }

    if (res != DW_DLV_OK) {
        last_error_ = "Failed to initialize DWARF: ";
        if (err) {
            last_error_ += dwarf_errmsg(err);
            dwarf_dealloc_error(dbg_, err);
        }
        ::close(fd_);
        fd_ = -1;
        return false;
    }

    path_ = path;
    is_open_ = true;
    return true;
#else
    last_error_ = "libdwarf not available";
    return false;
#endif
}

void DwarfSession::close() {
#ifdef DWARFSQL_HAS_LIBDWARF
    if (dbg_) {
#ifdef DW_DLC_READ
        Dwarf_Error err = nullptr;
        dwarf_finish(dbg_, &err);
#else
        dwarf_finish(dbg_);
#endif
        dbg_ = nullptr;
    }
    if (fd_ >= 0) {
#ifdef _WIN32
        _close(fd_);
#else
        ::close(fd_);
#endif
        fd_ = -1;
    }
#endif
    is_open_ = false;
    path_.clear();
}

std::vector<CompilationUnit> DwarfSession::get_compilation_units() const {
    std::vector<CompilationUnit> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        CompilationUnit cu;
        cu.offset = get_die_offset(cu_die);
        cu.name = get_die_string(dbg_, cu_die, DW_AT_name);
        cu.comp_dir = get_die_string(dbg_, cu_die, DW_AT_comp_dir);
        cu.producer = get_die_string(dbg_, cu_die, DW_AT_producer);
        cu.language = static_cast<int>(get_die_unsigned(dbg_, cu_die, DW_AT_language, 0));
        cu.low_pc = get_die_unsigned(dbg_, cu_die, DW_AT_low_pc, 0);
        cu.high_pc = get_high_pc(dbg_, cu_die, cu.low_pc);

        result.push_back(cu);
        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<DieInfo> DwarfSession::get_functions(int64_t cu_filter) const {
    std::vector<DieInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        uint64_t cu_offset = get_die_offset(cu_die);

        // Skip if filtering by CU and this isn't the one
        if (cu_filter >= 0 && cu_offset != static_cast<uint64_t>(cu_filter)) {
            dwarf_dealloc_die(cu_die);
            continue;
        }

        traverse_die(dbg_, cu_die, 0, [&](Dwarf_Die die, int depth) {
            int tag = get_die_tag(die);
            if (tag != DW_TAG_subprogram) return;

            DieInfo info;
            info.offset = get_die_offset(die);
            info.tag = tag;
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.linkage_name = get_die_string(dbg_, die, DW_AT_linkage_name);
            if (info.linkage_name.empty()) {
                info.linkage_name = get_die_string(dbg_, die, DW_AT_MIPS_linkage_name);
            }
            info.low_pc = get_die_unsigned(dbg_, die, DW_AT_low_pc, 0);
            info.high_pc = get_high_pc(dbg_, die, info.low_pc);
            info.decl_line = static_cast<int>(get_die_signed(dbg_, die, DW_AT_decl_line, 0));
            info.is_external = get_die_flag(die, DW_AT_external);
            info.is_declaration = get_die_flag(die, DW_AT_declaration);
            info.cu_offset = cu_offset;
            info.type_name = get_type_name(dbg_, die);

            // DW_AT_inline: declared inline, or inlined by the compiler.
            Dwarf_Attribute at;
            if (dwarf_attr(die, DW_AT_inline, &at, &err) == DW_DLV_OK) {
                Dwarf_Unsigned val;
                if (dwarf_formudata(at, &val, &err) == DW_DLV_OK) {
                    info.is_inline = (val != DW_INL_not_inlined);
                }
                dwarf_dealloc_attribute(at);
            }

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<DieInfo> DwarfSession::get_variables(int64_t cu_filter, int64_t func_filter) const {
    std::vector<DieInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        uint64_t cu_offset = get_die_offset(cu_die);

        if (cu_filter >= 0 && cu_offset != static_cast<uint64_t>(cu_filter)) {
            dwarf_dealloc_die(cu_die);
            continue;
        }

        traverse_die_path(dbg_, cu_die, [&](Dwarf_Die die, int, const DiePath& path) {
            int tag = get_die_tag(die);
            if (tag != DW_TAG_variable && tag != DW_TAG_formal_parameter) return;

            // A formal parameter of a function *type* (a function pointer or a
            // prototype) describes a type, not storage.
            if (tag == DW_TAG_formal_parameter && parent_tag(path) == DW_TAG_subroutine_type) {
                return;
            }

            const DieAncestor* func = enclosing_function(path);
            int64_t func_offset = func ? static_cast<int64_t>(func->offset) : -1;
            if (func_filter >= 0 && func_offset != func_filter) return;

            DieInfo info;
            info.offset = get_die_offset(die);
            info.tag = tag;
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.decl_line = static_cast<int>(get_die_signed(dbg_, die, DW_AT_decl_line, 0));
            info.is_external = get_die_flag(die, DW_AT_external);
            info.cu_offset = cu_offset;
            info.func_offset = func_offset;
            info.type_name = get_type_name(dbg_, die);
            info.location = get_location_string(dbg_, die, DW_AT_location);

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<DieInfo> DwarfSession::get_types(int64_t cu_filter) const {
    std::vector<DieInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        uint64_t cu_offset = get_die_offset(cu_die);

        if (cu_filter >= 0 && cu_offset != static_cast<uint64_t>(cu_filter)) {
            dwarf_dealloc_die(cu_die);
            continue;
        }

        traverse_die(dbg_, cu_die, 0, [&](Dwarf_Die die, int depth) {
            int tag = get_die_tag(die);

            // Type tags we care about
            if (tag != DW_TAG_base_type &&
                tag != DW_TAG_typedef &&
                tag != DW_TAG_pointer_type &&
                tag != DW_TAG_reference_type &&
                tag != DW_TAG_rvalue_reference_type &&
                tag != DW_TAG_const_type &&
                tag != DW_TAG_volatile_type &&
                tag != DW_TAG_array_type) {
                return;
            }

            DieInfo info;
            info.offset = get_die_offset(die);
            info.tag = tag;
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.byte_size = get_die_signed(dbg_, die, DW_AT_byte_size, -1);
            info.cu_offset = cu_offset;

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<DieInfo> DwarfSession::get_structs(int64_t cu_filter) const {
    std::vector<DieInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        uint64_t cu_offset = get_die_offset(cu_die);

        if (cu_filter >= 0 && cu_offset != static_cast<uint64_t>(cu_filter)) {
            dwarf_dealloc_die(cu_die);
            continue;
        }

        traverse_die(dbg_, cu_die, 0, [&](Dwarf_Die die, int depth) {
            int tag = get_die_tag(die);

            if (tag != DW_TAG_structure_type &&
                tag != DW_TAG_class_type &&
                tag != DW_TAG_union_type) {
                return;
            }

            DieInfo info;
            info.offset = get_die_offset(die);
            info.tag = tag;
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.byte_size = get_die_signed(dbg_, die, DW_AT_byte_size, -1);
            info.is_declaration = get_die_flag(die, DW_AT_declaration);
            info.cu_offset = cu_offset;

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<DieInfo> DwarfSession::get_struct_members(uint64_t struct_offset) const {
    std::vector<DieInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Die struct_die;
    Dwarf_Bool is_info = true;

    if (dwarf_offdie_b(dbg_, struct_offset, is_info, &struct_die, &err) != DW_DLV_OK) {
        return result;
    }

    Dwarf_Die child;
    if (dwarf_child(struct_die, &child, &err) == DW_DLV_OK) {
        do {
            int tag = get_die_tag(child);
            if (tag == DW_TAG_member) {
                DieInfo info;
                info.offset = get_die_offset(child);
                info.tag = tag;
                info.name = get_die_string(dbg_, child, DW_AT_name);

                // Get data member location (offset in struct)
                Dwarf_Attribute at;
                if (dwarf_attr(child, DW_AT_data_member_location, &at, &err) == DW_DLV_OK) {
                    Dwarf_Unsigned loc;
                    if (dwarf_formudata(at, &loc, &err) == DW_DLV_OK) {
                        info.low_pc = loc;  // Using low_pc to store offset
                    }
                    dwarf_dealloc_attribute(at);
                }

                // Bit field info. DWARF 4+ gives DW_AT_data_bit_offset (from the
                // start of the struct); DWARF 2/3 gave DW_AT_bit_offset.
                info.byte_size = get_die_signed(dbg_, child, DW_AT_bit_size, 0);
                if (has_die_attr(child, DW_AT_data_bit_offset)) {
                    info.decl_line = static_cast<int>(get_die_signed(dbg_, child, DW_AT_data_bit_offset, 0));
                } else {
                    info.decl_line = static_cast<int>(get_die_signed(dbg_, child, DW_AT_bit_offset, 0));
                }
                info.type_name = get_type_name(dbg_, child);

                result.push_back(info);
            }

            Dwarf_Die sibling;
            if (dwarf_siblingof_b(dbg_, child, true, &sibling, &err) != DW_DLV_OK) {
                dwarf_dealloc_die(child);
                break;
            }
            dwarf_dealloc_die(child);
            child = sibling;
        } while (true);
    }

    dwarf_dealloc_die(struct_die);
#endif

    return result;
}

std::vector<DieInfo> DwarfSession::get_enums(int64_t cu_filter) const {
    std::vector<DieInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        uint64_t cu_offset = get_die_offset(cu_die);

        if (cu_filter >= 0 && cu_offset != static_cast<uint64_t>(cu_filter)) {
            dwarf_dealloc_die(cu_die);
            continue;
        }

        traverse_die(dbg_, cu_die, 0, [&](Dwarf_Die die, int depth) {
            int tag = get_die_tag(die);

            if (tag != DW_TAG_enumeration_type) return;

            DieInfo info;
            info.offset = get_die_offset(die);
            info.tag = tag;
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.byte_size = get_die_signed(dbg_, die, DW_AT_byte_size, -1);
            info.cu_offset = cu_offset;

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<DieInfo> DwarfSession::get_enum_values(uint64_t enum_offset) const {
    std::vector<DieInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Die enum_die;
    Dwarf_Bool is_info = true;

    if (dwarf_offdie_b(dbg_, enum_offset, is_info, &enum_die, &err) != DW_DLV_OK) {
        return result;
    }

    Dwarf_Die child;
    if (dwarf_child(enum_die, &child, &err) == DW_DLV_OK) {
        do {
            int tag = get_die_tag(child);
            if (tag == DW_TAG_enumerator) {
                DieInfo info;
                info.offset = get_die_offset(child);
                info.tag = tag;
                info.name = get_die_string(dbg_, child, DW_AT_name);
                info.byte_size = get_die_signed(dbg_, child, DW_AT_const_value, 0);

                result.push_back(info);
            }

            Dwarf_Die sibling;
            if (dwarf_siblingof_b(dbg_, child, true, &sibling, &err) != DW_DLV_OK) {
                dwarf_dealloc_die(child);
                break;
            }
            dwarf_dealloc_die(child);
            child = sibling;
        } while (true);
    }

    dwarf_dealloc_die(enum_die);
#endif

    return result;
}

std::vector<LineInfo> DwarfSession::get_line_info(int64_t cu_filter) const {
    std::vector<LineInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        uint64_t cu_offset = get_die_offset(cu_die);

        if (cu_filter >= 0 && cu_offset != static_cast<uint64_t>(cu_filter)) {
            dwarf_dealloc_die(cu_die);
            continue;
        }

        // Get line context
        Dwarf_Line_Context line_context;
        Dwarf_Unsigned line_version;
        Dwarf_Small table_count;

        int res = dwarf_srclines_b(cu_die, &line_version, &table_count, &line_context, &err);
        if (res != DW_DLV_OK) {
            dwarf_dealloc_die(cu_die);
            continue;
        }

        Dwarf_Line* lines;
        Dwarf_Signed line_count;

        res = dwarf_srclines_from_linecontext(line_context, &lines, &line_count, &err);
        if (res == DW_DLV_OK) {
            for (Dwarf_Signed i = 0; i < line_count; ++i) {
                LineInfo info;

                Dwarf_Addr addr;
                if (dwarf_lineaddr(lines[i], &addr, &err) == DW_DLV_OK) {
                    info.address = addr;
                }

                char* filename;
                if (dwarf_linesrc(lines[i], &filename, &err) == DW_DLV_OK) {
                    info.file = filename;
                }

                Dwarf_Unsigned lineno;
                if (dwarf_lineno(lines[i], &lineno, &err) == DW_DLV_OK) {
                    info.line = static_cast<int>(lineno);
                }

                Dwarf_Unsigned col;
                if (dwarf_lineoff_b(lines[i], &col, &err) == DW_DLV_OK) {
                    info.column = static_cast<int>(col);
                }

                Dwarf_Bool is_stmt;
                if (dwarf_linebeginstatement(lines[i], &is_stmt, &err) == DW_DLV_OK) {
                    info.is_stmt = is_stmt != 0;
                }

                Dwarf_Bool bb;
                if (dwarf_lineblock(lines[i], &bb, &err) == DW_DLV_OK) {
                    info.basic_block = bb != 0;
                }

                Dwarf_Bool end_seq;
                if (dwarf_lineendsequence(lines[i], &end_seq, &err) == DW_DLV_OK) {
                    info.end_sequence = end_seq != 0;
                }

                result.push_back(info);
            }
        }

        dwarf_srclines_dealloc_b(line_context);
        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<ParameterInfo> DwarfSession::get_parameters(int64_t func_filter) const {
    std::vector<ParameterInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        // Parameters are the direct DW_TAG_formal_parameter children of a
        // subprogram, numbered in order. Those of function types (subroutine
        // types) and of inlined instances belong to no function's signature.
        uint64_t index_owner = 0;
        int param_index = 0;

        traverse_die_path(dbg_, cu_die, [&](Dwarf_Die die, int, const DiePath& path) {
            if (get_die_tag(die) != DW_TAG_formal_parameter) return;
            if (path.empty() || path.back().tag != DW_TAG_subprogram) return;

            uint64_t func = path.back().offset;
            if (func != index_owner) {
                index_owner = func;
                param_index = 0;
            }
            int index = param_index++;

            if (func_filter >= 0 && func != static_cast<uint64_t>(func_filter)) {
                return;
            }

            ParameterInfo info;
            info.offset = get_die_offset(die);
            info.func_offset = func;
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.type = get_type_name(dbg_, die);
            info.index = index;
            info.location = get_location_string(dbg_, die, DW_AT_location);

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<LocalVarInfo> DwarfSession::get_local_variables(int64_t func_filter) const {
    std::vector<LocalVarInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        traverse_die_path(dbg_, cu_die, [&](Dwarf_Die die, int, const DiePath& path) {
            if (get_die_tag(die) != DW_TAG_variable) return;

            // Only variables inside a function: not globals, not static data
            // members declared in a class.
            const DieAncestor* func = enclosing_function(path);
            if (!func) return;

            if (func_filter >= 0 && func->offset != static_cast<uint64_t>(func_filter)) {
                return;
            }

            const DieAncestor* scope = innermost_scope(path);

            LocalVarInfo info;
            info.offset = get_die_offset(die);
            info.func_offset = func->offset;
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.type = get_type_name(dbg_, die);
            info.location = get_location_string(dbg_, die, DW_AT_location);
            info.decl_line = static_cast<int>(get_die_signed(dbg_, die, DW_AT_decl_line, 0));
            info.scope_low_pc = scope ? scope->low_pc : 0;
            info.scope_high_pc = scope ? scope->high_pc : 0;

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<BaseClassInfo> DwarfSession::get_base_classes() const {
    std::vector<BaseClassInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        traverse_die_path(dbg_, cu_die, [&](Dwarf_Die die, int, const DiePath& path) {
            if (get_die_tag(die) != DW_TAG_inheritance) return;
            // DW_TAG_inheritance is a direct child of the derived class.
            if (path.empty()) return;

            BaseClassInfo info;
            info.derived_offset = path.back().offset;
            info.derived_name = get_die_name_at(dbg_, path.back().offset);
            info.base_offset = get_die_ref(dbg_, die, DW_AT_type);

            // Get base class name by following the type reference
            Dwarf_Die base_die;
            if (dwarf_offdie_b(dbg_, info.base_offset, true, &base_die, &err) == DW_DLV_OK) {
                info.base_name = get_die_string(dbg_, base_die, DW_AT_name);
                dwarf_dealloc_die(base_die);
            }

            info.data_member_offset = get_die_signed(dbg_, die, DW_AT_data_member_location, 0);
            info.is_virtual = has_die_attr(die, DW_AT_virtuality);
            info.access = static_cast<int>(get_die_unsigned(dbg_, die, DW_AT_accessibility, DW_ACCESS_private));

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<CallInfo> DwarfSession::get_calls() const {
    std::vector<CallInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        traverse_die_path(dbg_, cu_die, [&](Dwarf_Die die, int, const DiePath& path) {
            int tag = get_die_tag(die);

            // DWARF 5 call site
            if (tag != DW_TAG_call_site && tag != DW_TAG_GNU_call_site) return;

            CallInfo info;
            if (const DieAncestor* caller = enclosing_function(path)) {
                info.caller_offset = caller->offset;
                info.caller_name = get_die_name_at(dbg_, caller->offset);
            }

            // Get callee through DW_AT_call_origin
            uint64_t callee_off = get_die_ref(dbg_, die, DW_AT_call_origin);
            if (callee_off == 0) {
                callee_off = get_die_ref(dbg_, die, DW_AT_abstract_origin);
            }

            if (callee_off != 0) {
                info.callee_offset = callee_off;
                Dwarf_Die callee_die;
                if (dwarf_offdie_b(dbg_, callee_off, true, &callee_die, &err) == DW_DLV_OK) {
                    info.callee_name = get_die_string(dbg_, callee_die, DW_AT_name);
                    dwarf_dealloc_die(callee_die);
                }
            }

            info.call_pc = get_die_unsigned(dbg_, die, DW_AT_call_return_pc, 0);
            if (info.call_pc == 0) {
                info.call_pc = get_die_unsigned(dbg_, die, DW_AT_low_pc, 0);
            }
            info.call_line = static_cast<int>(get_die_signed(dbg_, die, DW_AT_call_line, 0));
            info.is_tail_call = get_die_flag(die, DW_AT_call_tail_call);

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<InlinedCallInfo> DwarfSession::get_inlined_calls() const {
    std::vector<InlinedCallInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        traverse_die_path(dbg_, cu_die, [&](Dwarf_Die die, int, const DiePath& path) {
            if (get_die_tag(die) != DW_TAG_inlined_subroutine) return;

            InlinedCallInfo info;
            info.offset = get_die_offset(die);
            info.abstract_origin = get_die_ref(dbg_, die, DW_AT_abstract_origin);
            if (const DieAncestor* caller = enclosing_function(path)) {
                info.caller_offset = caller->offset;
            }

            // Get name from abstract origin
            if (info.abstract_origin != 0) {
                Dwarf_Die origin_die;
                if (dwarf_offdie_b(dbg_, info.abstract_origin, true, &origin_die, &err) == DW_DLV_OK) {
                    info.name = get_die_string(dbg_, origin_die, DW_AT_name);
                    dwarf_dealloc_die(origin_die);
                }
            }

            info.low_pc = get_die_unsigned(dbg_, die, DW_AT_low_pc, 0);
            info.high_pc = get_high_pc(dbg_, die, info.low_pc);
            info.call_line = static_cast<int>(get_die_signed(dbg_, die, DW_AT_call_line, 0));
            info.call_column = static_cast<int>(get_die_signed(dbg_, die, DW_AT_call_column, 0));

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

std::vector<NamespaceInfo> DwarfSession::get_namespaces() const {
    std::vector<NamespaceInfo> result;

#ifdef DWARFSQL_HAS_LIBDWARF
    if (!is_open_) return result;

    Dwarf_Error err = nullptr;
    Dwarf_Unsigned cu_header_length;
    Dwarf_Half version_stamp;
    Dwarf_Off abbrev_offset;
    Dwarf_Half address_size;
    Dwarf_Half length_size;
    Dwarf_Half extension_size;
    Dwarf_Sig8 type_signature;
    Dwarf_Unsigned typeoffset;
    Dwarf_Unsigned next_cu_header;
    Dwarf_Half header_cu_type;

    bool is_info = true;

    while (dwarf_next_cu_header_d(dbg_, is_info,
                                  &cu_header_length, &version_stamp,
                                  &abbrev_offset, &address_size,
                                  &length_size, &extension_size,
                                  &type_signature, &typeoffset,
                                  &next_cu_header, &header_cu_type,
                                  &err) == DW_DLV_OK) {

        Dwarf_Die cu_die;
        if (dwarf_siblingof_b(dbg_, nullptr, is_info, &cu_die, &err) != DW_DLV_OK) {
            continue;
        }

        traverse_die_path(dbg_, cu_die, [&](Dwarf_Die die, int, const DiePath& path) {
            if (get_die_tag(die) != DW_TAG_namespace) return;

            NamespaceInfo info;
            info.offset = get_die_offset(die);
            info.name = get_die_string(dbg_, die, DW_AT_name);
            info.parent_offset = 0;  // top level
            for (auto it = path.rbegin(); it != path.rend(); ++it) {
                if (it->tag == DW_TAG_namespace) {
                    info.parent_offset = it->offset;
                    break;
                }
            }
            info.is_anonymous = info.name.empty();

            result.push_back(info);
        });

        dwarf_dealloc_die(cu_die);
    }
#endif

    return result;
}

} // namespace dwarfsql
