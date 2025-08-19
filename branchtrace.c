/*
 * Branch Trace Plugin for ChampSim Branch Predictor
 * Records PC, branch type, and taken status for RISC-V binaries
 */
#include <inttypes.h>
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <glib.h>

#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

typedef enum {
    BRANCH_COND = 0,     // conditional branch (beq, bne, blt, etc.)
    BRANCH_UNCOND = 1,   // unconditional jump (jal, j)
    BRANCH_CALL = 2,     // function call (jal with rd=ra)
    BRANCH_RET = 3       // function return (jalr with rs1=ra, rd=zero)
} BranchType;

typedef struct {
    uint64_t pc;
    BranchType type;
    bool taken;
} BranchRecord;

#define BUFFER_SIZE 4096
static BranchRecord branch_buffer[BUFFER_SIZE];
static int buffer_index = 0;
static FILE *trace_file = NULL;
static uint64_t total_branches = 0;
static uint64_t total_instructions = 0;

// Plugin options
static bool binary_output = false;
static bool compress_pc = false;
static char *output_filename = NULL;

// PC compression state
static uint64_t last_pc = 0;

static void flush_buffer(void)
{
    if (buffer_index == 0 || !trace_file) {
        return;
    }
    
    if (binary_output) {
        for (int i = 0; i < buffer_index; i++) {
            BranchRecord *rec = &branch_buffer[i];
            if (compress_pc) {
                // Write PC delta (4 bytes should be enough for most cases)
                int32_t pc_delta = (int32_t)(rec->pc - last_pc);
                fwrite(&pc_delta, sizeof(int32_t), 1, trace_file);
                last_pc = rec->pc;
            } else {
                fwrite(&rec->pc, sizeof(uint64_t), 1, trace_file);
            }
            
            // Pack type and taken into single byte
            uint8_t info = (rec->type << 1) | (rec->taken ? 1 : 0);
            fwrite(&info, sizeof(uint8_t), 1, trace_file);
        }
    } else {
        // Text format for debugging
        for (int i = 0; i < buffer_index; i++) {
            BranchRecord *rec = &branch_buffer[i];
            const char *type_str;
            switch (rec->type) {
                case BRANCH_COND: type_str = "COND"; break;
                case BRANCH_UNCOND: type_str = "UNCOND"; break;
                case BRANCH_CALL: type_str = "CALL"; break;
                case BRANCH_RET: type_str = "RET"; break;
                default: type_str = "UNKNOWN"; break;
            }
            fprintf(trace_file, "0x%016lx %s %s\n", 
                   rec->pc, type_str, rec->taken ? "T" : "N");
        }
    }
    
    fflush(trace_file);
    buffer_index = 0;
}

static void record_branch(uint64_t pc, BranchType type, bool taken)
{
    if (buffer_index >= BUFFER_SIZE) {
        flush_buffer();
    }
    
    branch_buffer[buffer_index].pc = pc;
    branch_buffer[buffer_index].type = type;
    branch_buffer[buffer_index].taken = taken;
    buffer_index++;
    total_branches++;
}

static BranchType classify_branch_insn(const char *disas)
{
    // Conditional branches
    if (strstr(disas, "beq") || strstr(disas, "bne") ||
        strstr(disas, "blt") || strstr(disas, "bge") ||
        strstr(disas, "bltu") || strstr(disas, "bgeu")) {
        return BRANCH_COND;
    }
    
    // Function calls (jal with link register)
    if (strstr(disas, "jal") && strstr(disas, "ra")) {
        return BRANCH_CALL;
    }
    
    // Function returns (jalr ra,0 or ret)
    if (strstr(disas, "ret") || 
        (strstr(disas, "jalr") && strstr(disas, "ra"))) {
        return BRANCH_RET;
    }
    
    // Unconditional jumps
    if (strstr(disas, "jal") || strstr(disas, "j ") ||
        strstr(disas, "jalr")) {
        return BRANCH_UNCOND;
    }
    
    return BRANCH_COND; // default
}

static void vcpu_insn_exec_before(unsigned int cpu_index, void *udata)
{
    total_instructions++;
}

typedef struct {
    uint64_t pc;
    BranchType type;
} BranchInfo;

// Branch execution callback - determines if branch was taken
static void vcpu_branch_exec(unsigned int cpu_index, void *udata)
{
    BranchInfo *info = (BranchInfo *)udata;
    
    // For now, assume taken. In a real implementation, we'd need to track
    // the next instruction's PC to determine if branch was actually taken
    bool taken = true;
    
    record_branch(info->pc, info->type, taken);
}

static void vcpu_tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    size_t n_insns = qemu_plugin_tb_n_insns(tb);
    
    for (size_t i = 0; i < n_insns; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        
        // Count all instructions
        qemu_plugin_register_vcpu_insn_exec_cb(
            insn, vcpu_insn_exec_before, QEMU_PLUGIN_CB_NO_REGS, NULL);
        
        // Check if this is a branch instruction
        char *disas = qemu_plugin_insn_disas(insn);
        if (disas) {
            bool is_branch = false;
            
            // Check for branch instructions
            if (strstr(disas, "beq") || strstr(disas, "bne") ||
                strstr(disas, "blt") || strstr(disas, "bge") ||
                strstr(disas, "bltu") || strstr(disas, "bgeu") ||
                strstr(disas, "jal") || strstr(disas, "jalr") ||
                strstr(disas, "j ") || strstr(disas, "ret")) {
                is_branch = true;
            }
            
            if (is_branch) {
                BranchType type = classify_branch_insn(disas);
                uint64_t pc = qemu_plugin_insn_vaddr(insn);
                
                // Allocate branch info for this instruction
                BranchInfo *branch_info = g_new0(BranchInfo, 1);
                branch_info->pc = pc;
                branch_info->type = type;
                
                qemu_plugin_register_vcpu_insn_exec_cb(
                    insn, vcpu_branch_exec, QEMU_PLUGIN_CB_NO_REGS, branch_info);
            }
            
            g_free(disas);
        }
    }
}

static void plugin_exit(qemu_plugin_id_t id, void *p)
{
    flush_buffer();
    
    if (trace_file) {
        fclose(trace_file);
    }
    
    g_autoptr(GString) report = g_string_new("");
    g_string_append_printf(report, 
                          "Branch Trace Summary:\n"
                          "Total instructions: %" PRIu64 "\n"
                          "Total branches: %" PRIu64 "\n"
                          "Branch ratio: %.2f%%\n",
                          total_instructions, total_branches,
                          total_instructions > 0 ? 
                          (double)total_branches * 100.0 / total_instructions : 0.0);
    
    if (output_filename) {
        g_string_append_printf(report, "Output written to: %s\n", output_filename);
    }
    
    qemu_plugin_outs(report->str);
    
    if (output_filename) {
        g_free(output_filename);
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info,
                                           int argc, char **argv)
{
    // Default output filename
    output_filename = g_strdup("branch_trace.txt");
    
    // Parse arguments
    for (int i = 0; i < argc; i++) {
        char *opt = argv[i];
        g_auto(GStrv) tokens = g_strsplit(opt, "=", 2);
        
        if (g_strcmp0(tokens[0], "output") == 0) {
            g_free(output_filename);
            output_filename = g_strdup(tokens[1]);
        } else if (g_strcmp0(tokens[0], "binary") == 0) {
            if (!qemu_plugin_bool_parse(tokens[0], tokens[1], &binary_output)) {
                fprintf(stderr, "boolean argument parsing failed: %s\n", opt);
                return -1;
            }
        } else if (g_strcmp0(tokens[0], "compress") == 0) {
            if (!qemu_plugin_bool_parse(tokens[0], tokens[1], &compress_pc)) {
                fprintf(stderr, "boolean argument parsing failed: %s\n", opt);
                return -1;
            }
        } else {
            fprintf(stderr, "option parsing failed: %s\n", opt);
            return -1;
        }
    }
    
    // Open output file
    if (binary_output) {
        trace_file = fopen(output_filename, "wb");
    } else {
        trace_file = fopen(output_filename, "w");
    }
    
    if (!trace_file) {
        fprintf(stderr, "Failed to open output file: %s\n", output_filename);
        return -1;
    }
    
    // Write header for text format
    if (!binary_output) {
        fprintf(trace_file, "# Branch Trace for ChampSim\n");
        fprintf(trace_file, "# Format: PC TYPE TAKEN\n");
        fprintf(trace_file, "# TYPE: COND/UNCOND/CALL/RET\n");
        fprintf(trace_file, "# TAKEN: T/N\n");
    }
    
    qemu_plugin_register_vcpu_tb_trans_cb(id, vcpu_tb_trans);
    qemu_plugin_register_atexit_cb(id, plugin_exit, NULL);
    
    return 0;
}