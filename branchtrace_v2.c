/*
 * Branch Trace Plugin for ChampSim Branch Predictor (Version 2)
 * Uses Translation Block analysis for accurate taken/not-taken detection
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

typedef struct {
    uint64_t tb_start;           // TB起始地址
    uint64_t tb_end;             // TB结束地址
    uint64_t branch_pc;          // 分支指令地址（如果有）
    BranchType branch_type;      // 分支类型
    bool has_branch;             // 这个TB是否包含分支
    uint64_t fall_through;       // fall-through地址
    size_t n_insns;              // TB中指令数量
} TBInfo;

#define BUFFER_SIZE 4096
static BranchRecord branch_buffer[BUFFER_SIZE];
static int buffer_index = 0;
static FILE *trace_file = NULL;
static uint64_t total_branches = 0;
static uint64_t total_instructions = 0;
static uint64_t total_tbs = 0;

// Plugin options
static bool binary_output = false;
static bool compress_pc = false;
static bool debug_mode = false;
static char *output_filename = NULL;

// PC compression state
static uint64_t last_pc = 0;

// State tracking for branch taken detection
static uint64_t last_branch_pc = 0;
static uint64_t last_fall_through = 0;
static BranchType last_branch_type = BRANCH_COND;
static bool pending_branch = false;

static void flush_buffer(void)
{
    if (buffer_index == 0 || !trace_file) {
        return;
    }
    
    if (binary_output) {
        for (int i = 0; i < buffer_index; i++) {
            BranchRecord *rec = &branch_buffer[i];
            if (compress_pc) {
                int32_t pc_delta = (int32_t)(rec->pc - last_pc);
                fwrite(&pc_delta, sizeof(int32_t), 1, trace_file);
                last_pc = rec->pc;
            } else {
                fwrite(&rec->pc, sizeof(uint64_t), 1, trace_file);
            }
            
            uint8_t info = (rec->type << 1) | (rec->taken ? 1 : 0);
            fwrite(&info, sizeof(uint8_t), 1, trace_file);
        }
    } else {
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
    
    if (debug_mode) {
        const char *type_str;
        switch (type) {
            case BRANCH_COND: type_str = "COND"; break;
            case BRANCH_UNCOND: type_str = "UNCOND"; break;
            case BRANCH_CALL: type_str = "CALL"; break;
            case BRANCH_RET: type_str = "RET"; break;
            default: type_str = "UNKNOWN"; break;
        }
        printf("[DEBUG] Branch: 0x%lx %s %s\n", pc, type_str, taken ? "T" : "N");
    }
}

static bool is_branch_instruction(const char *disas)
{
    if (!disas) return false;
    
    return (strstr(disas, "beq") || strstr(disas, "bne") ||
            strstr(disas, "blt") || strstr(disas, "bge") ||
            strstr(disas, "bltu") || strstr(disas, "bgeu") ||
            strstr(disas, "jal") || strstr(disas, "jalr") ||
            strstr(disas, "j ") || strstr(disas, "ret"));
}

static BranchType classify_branch_insn(const char *disas)
{
    if (strstr(disas, "beq") || strstr(disas, "bne") ||
        strstr(disas, "blt") || strstr(disas, "bge") ||
        strstr(disas, "bltu") || strstr(disas, "bgeu")) {
        return BRANCH_COND;
    }
    
    if (strstr(disas, "jal") && strstr(disas, "ra")) {
        return BRANCH_CALL;
    }
    
    if (strstr(disas, "ret") || 
        (strstr(disas, "jalr") && strstr(disas, "ra"))) {
        return BRANCH_RET;
    }
    
    if (strstr(disas, "jal") || strstr(disas, "j ") ||
        strstr(disas, "jalr")) {
        return BRANCH_UNCOND;
    }
    
    return BRANCH_COND;
}

static void vcpu_tb_exec_with_branch(unsigned int cpu_index, void *udata)
{
    TBInfo *tb_info = (TBInfo *)udata;
    total_tbs++;
    
    if (debug_mode) {
        printf("[DEBUG] TB exec: 0x%lx-0x%lx, %zu insns, has_branch=%d\n",
               tb_info->tb_start, tb_info->tb_end, tb_info->n_insns, tb_info->has_branch);
    }
    
    // Step 1: 处理上一个TB中的pending分支
    // 原理：通过当前TB的起始地址判断上一个分支是否taken
    if (pending_branch) {
        bool taken;
        
        if (last_branch_type == BRANCH_COND) {
            // 对于条件分支：
            // - 如果当前TB从fall-through地址开始 -> not taken
            // - 如果当前TB从其他地址开始 -> taken
            taken = (tb_info->tb_start != last_fall_through);
            
            if (debug_mode) {
                printf("[DEBUG] Resolving pending conditional branch:\n");
                printf("  Branch PC: 0x%lx\n", last_branch_pc);
                printf("  Expected fall-through: 0x%lx\n", last_fall_through);
                printf("  Actual next TB start: 0x%lx\n", tb_info->tb_start);
                printf("  Result: %s\n", taken ? "TAKEN" : "NOT_TAKEN");
            }
        } else {
            // 无条件分支（jal, jalr, call, ret）总是taken
            taken = true;
            
            if (debug_mode) {
                printf("[DEBUG] Resolving pending unconditional branch: TAKEN\n");
            }
        }
        
        // 记录分支结果
        record_branch(last_branch_pc, last_branch_type, taken);
        pending_branch = false;
    }
    
    // Step 2: 如果当前TB包含分支，设置为pending状态
    // 下一个TB执行时才能确定taken状态
    if (tb_info->has_branch) {
        last_branch_pc = tb_info->branch_pc;
        last_branch_type = tb_info->branch_type;
        last_fall_through = tb_info->fall_through;
        pending_branch = true;
        
        if (debug_mode) {
            printf("[DEBUG] Setting branch as pending:\n");
            printf("  Branch PC: 0x%lx\n", last_branch_pc);
            printf("  Fall-through: 0x%lx\n", last_fall_through);
        }
    }
}

static void vcpu_insn_exec_count(unsigned int cpu_index, void *udata)
{
    total_instructions++;
}

static void vcpu_tb_trans(qemu_plugin_id_t id, struct qemu_plugin_tb *tb)
{
    size_t n_insns = qemu_plugin_tb_n_insns(tb);
    uint64_t tb_start = qemu_plugin_tb_vaddr(tb);
    
    TBInfo *tb_info = g_new0(TBInfo, 1);
    tb_info->tb_start = tb_start;
    tb_info->tb_end = tb_start;
    tb_info->has_branch = false;
    tb_info->n_insns = n_insns;
    
    if (debug_mode) {
        g_autoptr(GString) debug_msg = g_string_new("");
        g_string_append_printf(debug_msg, "[DEBUG] TB TRANS: 0x%lx with %zu insns\n", 
                               tb_start, n_insns);
        qemu_plugin_outs(debug_msg->str);
        
        // 特别关注包含0x100bc的TB翻译
        if (tb_start <= 0x100bc && 0x100bc <= (tb_start + n_insns * 4)) {
            g_autoptr(GString) special_msg = g_string_new("");
            g_string_append_printf(special_msg, "[SPECIAL_TB] TB contains 0x100bc: start=0x%lx, n_insns=%zu\n",
                                  tb_start, n_insns);
            qemu_plugin_outs(special_msg->str);
        }
    }
    
    // 遍历TB中的所有指令
    for (size_t i = 0; i < n_insns; i++) {
        struct qemu_plugin_insn *insn = qemu_plugin_tb_get_insn(tb, i);
        uint64_t pc = qemu_plugin_insn_vaddr(insn);
        
        // 计数所有指令
        qemu_plugin_register_vcpu_insn_exec_cb(
            insn, vcpu_insn_exec_count, QEMU_PLUGIN_CB_NO_REGS, NULL);
        
        tb_info->tb_end = pc;  // 更新TB结束地址
        
        // 检查是否为分支指令
        char *disas = qemu_plugin_insn_disas(insn);
        
        // Debug: 打印所有指令的反汇编
        if (debug_mode) {
            g_autoptr(GString) debug_msg = g_string_new("");
            g_string_append_printf(debug_msg, "[DEBUG] Instruction at 0x%lx: %s\n", 
                                   pc, disas ? disas : "NULL_DISASM");
            qemu_plugin_outs(debug_msg->str);
            
            // 特别关注0x100bc地址的指令
            if (pc == 0x100bc) {
                g_autoptr(GString) special_debug = g_string_new("");
                g_string_append_printf(special_debug, "[SPECIAL_DEBUG] 0x100bc disas: '%s'\n", 
                                      disas ? disas : "NULL");
                g_string_append_printf(special_debug, "[SPECIAL_DEBUG] is_branch_instruction result: %s\n",
                                      (disas && is_branch_instruction(disas)) ? "TRUE" : "FALSE");
                if (disas) {
                    g_string_append_printf(special_debug, "[SPECIAL_DEBUG] strstr(disas, \"bge\"): %s\n",
                                          strstr(disas, "bge") ? "FOUND" : "NOT_FOUND");
                }
                qemu_plugin_outs(special_debug->str);
            }
        }
        
        if (disas && is_branch_instruction(disas)) {
            tb_info->has_branch = true;
            tb_info->branch_pc = pc;
            tb_info->branch_type = classify_branch_insn(disas);
            tb_info->fall_through = pc + qemu_plugin_insn_size(insn);
            
            if (debug_mode) {
                printf("[DEBUG] Found branch in TB: 0x%lx, type=%d, disas=%s\n",
                       pc, tb_info->branch_type, disas);
            }
        }
        
        if (disas) {
            g_free(disas);
        }
    }
    
    // 注册TB执行回调
    qemu_plugin_register_vcpu_tb_exec_cb(tb, vcpu_tb_exec_with_branch, 
                                         QEMU_PLUGIN_CB_NO_REGS, tb_info);
}

static void plugin_exit(qemu_plugin_id_t id, void *p)
{
    // 处理程序结束时可能还有的pending分支
    // 对于程序最后的分支，我们假设它是taken的（例如程序退出跳转）
    if (pending_branch) {
        bool taken = true; // 程序结束时的分支通常是taken
        record_branch(last_branch_pc, last_branch_type, taken);
        
        if (debug_mode) {
            printf("[DEBUG] Program exit: resolving final pending branch as TAKEN\n");
        }
    }
    
    flush_buffer();
    
    if (trace_file) {
        fclose(trace_file);
    }
    
    g_autoptr(GString) report = g_string_new("");
    g_string_append_printf(report, 
                          "Branch Trace Summary (v2 - TB delayed analysis):\n"
                          "Total instructions: %" PRIu64 "\n"
                          "Total branches: %" PRIu64 "\n"
                          "Total TBs: %" PRIu64 "\n"
                          "Branch ratio: %.2f%%\n",
                          total_instructions, total_branches, total_tbs,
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
    output_filename = g_strdup("branch_trace_v2.txt");
    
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
        } else if (g_strcmp0(tokens[0], "debug") == 0) {
            if (!qemu_plugin_bool_parse(tokens[0], tokens[1], &debug_mode)) {
                fprintf(stderr, "boolean argument parsing failed: %s\n", opt);
                return -1;
            }
        } else {
            fprintf(stderr, "option parsing failed: %s\n", opt);
            return -1;
        }
    }
    
    if (binary_output) {
        trace_file = fopen(output_filename, "wb");
    } else {
        trace_file = fopen(output_filename, "w");
    }
    
    if (!trace_file) {
        fprintf(stderr, "Failed to open output file: %s\n", output_filename);
        return -1;
    }
    
    if (!binary_output) {
        fprintf(trace_file, "# Branch Trace for ChampSim (v2 - TB analysis)\n");
        fprintf(trace_file, "# Format: PC TYPE TAKEN\n");
        fprintf(trace_file, "# TYPE: COND/UNCOND/CALL/RET\n");
        fprintf(trace_file, "# TAKEN: T/N\n");
    }
    
    qemu_plugin_register_vcpu_tb_trans_cb(id, vcpu_tb_trans);
    qemu_plugin_register_atexit_cb(id, plugin_exit, NULL);
    
    return 0;
}