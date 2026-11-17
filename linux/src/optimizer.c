#include "optimizer.h"
#include "arena.h"
#include "pgo.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static int folded_constants = 0;
static int dead_code_eliminations = 0;
static int unrolled_loops = 0;
static int escape_promotions = 0;
static int cse_eliminations = 0;

typedef struct OptInlineFunc {
    char name[128];
    int param_count;
    char param_names[16][64];
    ASTNode* return_expr;
    ASTNode* func_node;
    int is_single_return;
    struct OptInlineFunc* next;
} OptInlineFunc;

static OptInlineFunc* opt_inline_funcs = NULL;
static const char* opt_inline_stack[16];
static int opt_inline_depth = 0;
static int is_pure_expression(ASTNode* node);

static int has_member_access(ASTNode* node) {
    if (!node) return 0;
    if (node->type == AST_MEMBER_EXPR) return 1;
    return has_member_access(node->left) ||
           has_member_access(node->right) ||
           has_member_access(node->expr) ||
           has_member_access(node->args) ||
           has_member_access(node->callee) ||
           has_member_access(node->body) ||
           has_member_access(node->statements) ||
           has_member_access(node->return_value) ||
           has_member_access(node->next);
}

static void register_opt_inline_candidate(ASTNode* func) {
    if (!func || func->type != AST_FUNCTION_DECLARATION || !func->name || !func->body) return;
    if (has_member_access(func->body)) return;
    
    int is_single_return = 0;
    ASTNode* ret_expr = NULL;
    if (func->body->type == AST_BLOCK && func->body->statements != NULL) {
        if (func->body->statements->next == NULL && func->body->statements->type == AST_RETURN_STATEMENT) {
            is_single_return = 1;
            ret_expr = func->body->statements->return_value;
        }
    }

    int stmt_count = 0;
    if (func->body->type == AST_BLOCK) {
        ASTNode* st = func->body->statements;
        while (st != NULL) {
            stmt_count++;
            st = st->next;
        }
    }

    // Si se esta generando el perfil PGO, deshabilitar inlining para registrar las llamadas reales a cada funcion
    if (pgo_is_generate_enabled()) {
        return;
    }

    int max_stmts = 12;
    if (pgo_is_use_enabled()) {
        if (pgo_is_func_cold(func->name)) {
            // Funcion fria en perfil de ejecucion: no inlinear para evitar inflacion de codigo
            return;
        }
        if (pgo_is_func_hot(func->name)) {
            // Funcion caliente en perfil de ejecucion: triplicar presupuesto de inlining
            max_stmts = 36;
        }
    }
    if (!func->is_inline && !is_single_return && stmt_count > max_stmts) return;

    int pcount = 0;
    char pnames[16][64];
    ASTNode* p = func->params;
    while (p != NULL) {
        if (pcount >= 16) return;
        if (p->name != NULL) {
            strncpy(pnames[pcount], p->name, 63);
            pnames[pcount][63] = '\0';
            pcount++;
        }
        p = p->next;
    }

    OptInlineFunc* entry = malloc(sizeof(OptInlineFunc));
    strncpy(entry->name, func->name, 127);
    entry->name[127] = '\0';
    entry->param_count = pcount;
    for (int i = 0; i < pcount; i++) {
        strcpy(entry->param_names[i], pnames[i]);
    }
    entry->return_expr = ret_expr;
    entry->func_node = func;
    entry->is_single_return = is_single_return;
    entry->next = opt_inline_funcs;
    opt_inline_funcs = entry;
}

static void collect_opt_inline_candidates(ASTNode* node) {
    while (node != NULL) {
        if (node->type == AST_FUNCTION_DECLARATION) {
            if (!node->is_virtual && !node->is_override) {
                register_opt_inline_candidate(node);
            }
        } else if (node->type == AST_PROGRAM || node->type == AST_NAMESPACE) {
            if (node->children) collect_opt_inline_candidates(node->children);
            if (node->body) collect_opt_inline_candidates(node->body);
        }
        node = node->next;
    }
}

static int is_in_opt_inline_stack(const char* name) {
    for (int i = 0; i < opt_inline_depth; i++) {
        if (strcmp(opt_inline_stack[i], name) == 0) return 1;
    }
    return 0;
}

static int count_expr_param_usages(ASTNode* node, const char* name) {
    if (!node || !name) return 0;
    int count = 0;
    if (node->type == AST_IDENTIFIER && node->name && strcmp(node->name, name) == 0) {
        count = 1;
    }
    count += count_expr_param_usages(node->left, name);
    count += count_expr_param_usages(node->right, name);
    count += count_expr_param_usages(node->expr, name);
    count += count_expr_param_usages(node->args, name);
    count += count_expr_param_usages(node->next, name);
    return count;
}

static ASTNode* clone_expr_node(ASTNode* node) {
    if (!node) return NULL;
    ASTNode* c = create_ast_node(node->type, node->line);
    c->column = node->column;
    c->name = node->name ? strdup(node->name) : NULL;
    c->type_name = node->type_name ? strdup(node->type_name) : NULL;
    c->int_value = node->int_value;
    c->double_value = node->double_value;
    c->string_value = node->string_value ? strdup(node->string_value) : NULL;
    c->op = node->op;
    strncpy(c->op_str, node->op_str, sizeof(c->op_str));
    c->is_float = node->is_float;
    c->is_double = node->is_double;
    c->is_64bit = node->is_64bit;
    c->is_unsigned = node->is_unsigned;
    c->left = clone_expr_node(node->left);
    c->right = clone_expr_node(node->right);
    c->expr = clone_expr_node(node->expr);
    c->callee = clone_expr_node(node->callee);
    c->args = clone_expr_node(node->args);
    c->next = clone_expr_node(node->next);
    return c;
}

static ASTNode* clone_expr_and_replace_params(ASTNode* node, int pcount, char pnames[][64], ASTNode* args[]) {
    if (!node) return NULL;
    if (node->type == AST_IDENTIFIER && node->name) {
        for (int i = 0; i < pcount; i++) {
            if (strcmp(node->name, pnames[i]) == 0) {
                ASTNode* rep = clone_expr_node(args[i]);
                if (node->next) rep->next = clone_expr_and_replace_params(node->next, pcount, pnames, args);
                return rep;
            }
        }
    }
    ASTNode* c = create_ast_node(node->type, node->line);
    c->column = node->column;
    c->name = node->name ? strdup(node->name) : NULL;
    c->type_name = node->type_name ? strdup(node->type_name) : NULL;
    c->int_value = node->int_value;
    c->double_value = node->double_value;
    c->string_value = node->string_value ? strdup(node->string_value) : NULL;
    c->op = node->op;
    strncpy(c->op_str, node->op_str, sizeof(c->op_str));
    c->is_float = node->is_float;
    c->is_double = node->is_double;
    c->is_64bit = node->is_64bit;
    c->is_unsigned = node->is_unsigned;
    c->left = clone_expr_and_replace_params(node->left, pcount, pnames, args);
    c->right = clone_expr_and_replace_params(node->right, pcount, pnames, args);
    c->expr = clone_expr_and_replace_params(node->expr, pcount, pnames, args);
    c->callee = clone_expr_and_replace_params(node->callee, pcount, pnames, args);
    c->args = clone_expr_and_replace_params(node->args, pcount, pnames, args);
    c->next = clone_expr_and_replace_params(node->next, pcount, pnames, args);
    return c;
}

static ASTNode* try_inline_call_node(ASTNode* call_node) {
    if (!call_node || call_node->type != AST_CALL_EXPR || !call_node->callee || call_node->callee->type != AST_IDENTIFIER || !call_node->callee->name) return NULL;
    const char* fname = call_node->callee->name;
    if (is_in_opt_inline_stack(fname)) return NULL;
    if (opt_inline_depth >= 8) return NULL;

    OptInlineFunc* cand = opt_inline_funcs;
    while (cand != NULL) {
        if (strcmp(cand->name, fname) == 0) break;
        cand = cand->next;
    }
    if (cand == NULL || !cand->is_single_return || cand->return_expr == NULL) return NULL;

    ASTNode* arg_array[16];
    int arg_count = 0;
    ASTNode* a = call_node->args;
    while (a != NULL) {
        if (arg_count >= 16) return NULL;
        arg_array[arg_count++] = a;
        a = a->next;
    }
    if (arg_count != cand->param_count) return NULL;

    for (int i = 0; i < arg_count; i++) {
        if (!is_pure_expression(arg_array[i])) {
            int uses = count_expr_param_usages(cand->return_expr, cand->param_names[i]);
            if (uses > 1) return NULL;
        }
    }

    opt_inline_stack[opt_inline_depth++] = fname;
    ASTNode* inlined = clone_expr_and_replace_params(cand->return_expr, cand->param_count, cand->param_names, arg_array);
    opt_inline_depth--;
    return inlined;
}

int optimizer_get_folded_constants_count(void) {
    return folded_constants;
}

int optimizer_get_dead_code_eliminations_count(void) {
    return dead_code_eliminations;
}

int optimizer_get_unrolled_loops_count(void) {
    return unrolled_loops;
}

int optimizer_get_escape_promotions_count(void) {
    return escape_promotions;
}

int optimizer_get_cse_eliminations_count(void) {
    return cse_eliminations;
}

void optimizer_reset_stats(void) {
    folded_constants = 0;
    dead_code_eliminations = 0;
    unrolled_loops = 0;
    escape_promotions = 0;
    cse_eliminations = 0;
}

static ASTNode* make_number_node(int val, int line) {
    ASTNode* n = create_ast_node(AST_NUMBER, line);
    n->int_value = val;
    n->type_name = "int";
    return n;
}

static ASTNode* make_float_node(double val, int is_double, int line) {
    ASTNode* n = create_ast_node(AST_FLOAT_LITERAL, line);
    n->double_value = val;
    n->is_float = 1;
    n->is_double = is_double;
    n->type_name = is_double ? "double" : "float";
    return n;
}

static int are_expressions_equivalent(ASTNode* a, ASTNode* b) {
    if (!a || !b) return 0;
    if (a->type != b->type) return 0;
    if (a->type == AST_IDENTIFIER) {
        return (a->name && b->name && strcmp(a->name, b->name) == 0);
    }
    if (a->type == AST_NUMBER) {
        return a->int_value == b->int_value;
    }
    if (a->type == AST_FLOAT_LITERAL) {
        return a->double_value == b->double_value;
    }
    if (a->type == AST_BOOLEAN) {
        return a->int_value == b->int_value;
    }
    if (a->type == AST_BINARY_EXPR) {
        if (a->op != b->op) return 0;
        if (a->op_str[0] != '\0' || b->op_str[0] != '\0') {
            if (strcmp(a->op_str, b->op_str) != 0) return 0;
        }
        if (are_expressions_equivalent(a->left, b->left) &&
            are_expressions_equivalent(a->right, b->right)) {
            return 1;
        }
        // Identidades conmutativas (+, *, &, |, ^, ==)
        if (a->op == '+' || a->op == '*' || a->op == '&' || a->op == '|' || a->op == '^' ||
            (a->op_str[0] == '=' && a->op_str[1] == '=')) {
            return are_expressions_equivalent(a->left, b->right) &&
                   are_expressions_equivalent(a->right, b->left);
        }
        return 0;
    }
    if (a->type == AST_UNARY_EXPR) {
        if (a->op != b->op) return 0;
        return are_expressions_equivalent(a->left, b->left);
    }
    if (a->type == AST_INDEX_EXPR) {
        return are_expressions_equivalent(a->left, b->left) &&
               are_expressions_equivalent(a->expr, b->expr);
    }
    if (a->type == AST_MEMBER_EXPR) {
        if (a->name && b->name && strcmp(a->name, b->name) == 0) {
            return are_expressions_equivalent(a->left, b->left);
        }
        return 0;
    }
    return 0;
}

static int is_pure_expression(ASTNode* node) {
    if (!node) return 1;
    switch (node->type) {
        case AST_NUMBER:
        case AST_FLOAT_LITERAL:
        case AST_STRING:
        case AST_BOOLEAN:
        case AST_NULL:
        case AST_IDENTIFIER:
        case AST_SIZEOF:
            return 1;
        case AST_UNARY_EXPR:
            if (node->op == '+' || node->op == '-' || node->op == '!' || node->op == '~') {
                return is_pure_expression(node->left);
            }
            return 0;
        case AST_BINARY_EXPR:
            return is_pure_expression(node->left) && is_pure_expression(node->right);
        case AST_MEMBER_EXPR:
            return is_pure_expression(node->left);
        case AST_INDEX_EXPR:
            return is_pure_expression(node->left) && is_pure_expression(node->expr);
        default:
            return 0;
    }
}

static void collect_mutated_vars(ASTNode* n, const char** mut_list, int* count, int max_mut) {
    if (!n || *count >= max_mut) return;
    if (n->type == AST_ASSIGNMENT || n->type == AST_COMPOUND_ASSIGNMENT) {
        if (n->left && n->left->type == AST_IDENTIFIER && n->left->name) {
            mut_list[(*count)++] = n->left->name;
        } else if (n->left && n->left->type == AST_INDEX_EXPR && n->left->left && n->left->left->type == AST_IDENTIFIER && n->left->left->name) {
            mut_list[(*count)++] = n->left->left->name;
        } else if (n->left && n->left->type == AST_MEMBER_EXPR && n->left->left && n->left->left->type == AST_IDENTIFIER && n->left->left->name) {
            mut_list[(*count)++] = n->left->left->name;
        }
    } else if (n->type == AST_INC_DEC) {
        if (n->left && n->left->type == AST_IDENTIFIER && n->left->name) {
            mut_list[(*count)++] = n->left->name;
        } else if (n->left && n->left->type == AST_INDEX_EXPR && n->left->left && n->left->left->type == AST_IDENTIFIER && n->left->left->name) {
            mut_list[(*count)++] = n->left->left->name;
        }
    }
    collect_mutated_vars(n->left, mut_list, count, max_mut);
    collect_mutated_vars(n->right, mut_list, count, max_mut);
    collect_mutated_vars(n->expr, mut_list, count, max_mut);
    collect_mutated_vars(n->init_value, mut_list, count, max_mut);
    collect_mutated_vars(n->update_expr, mut_list, count, max_mut);
    collect_mutated_vars(n->body, mut_list, count, max_mut);
    collect_mutated_vars(n->else_branch, mut_list, count, max_mut);
    collect_mutated_vars(n->statements, mut_list, count, max_mut);
    collect_mutated_vars(n->args, mut_list, count, max_mut);
    collect_mutated_vars(n->next, mut_list, count, max_mut);
}

static int expr_uses_any_var(ASTNode* expr, const char** var_list, int count) {
    if (!expr) return 0;
    if (expr->type == AST_IDENTIFIER && expr->name) {
        for (int i = 0; i < count; i++) {
            if (strcmp(expr->name, var_list[i]) == 0) return 1;
        }
    }
    if (expr_uses_any_var(expr->left, var_list, count)) return 1;
    if (expr_uses_any_var(expr->right, var_list, count)) return 1;
    if (expr_uses_any_var(expr->expr, var_list, count)) return 1;
    if (expr_uses_any_var(expr->args, var_list, count)) return 1;
    if (expr_uses_any_var(expr->init_value, var_list, count)) return 1;
    return 0;
}

static ASTNode* clone_identifier_node(const char* name, int line) {
    ASTNode* n = create_ast_node(AST_IDENTIFIER, line);
    n->name = strdup(name);
    return n;
}

static ASTNode* replace_subexpr(ASTNode* tree, ASTNode* target, const char* rep_name) {
    if (!tree) return NULL;
    if (are_expressions_equivalent(tree, target)) {
        cse_eliminations++;
        folded_constants++;
        return clone_identifier_node(rep_name, tree->line);
    }
    if (tree->type == AST_ASSIGNMENT || tree->type == AST_COMPOUND_ASSIGNMENT) {
        tree->init_value = replace_subexpr(tree->init_value, target, rep_name);
        return tree;
    }
    tree->left = replace_subexpr(tree->left, target, rep_name);
    tree->right = replace_subexpr(tree->right, target, rep_name);
    tree->expr = replace_subexpr(tree->expr, target, rep_name);
    tree->init_value = replace_subexpr(tree->init_value, target, rep_name);
    tree->args = replace_subexpr(tree->args, target, rep_name);
    tree->return_value = replace_subexpr(tree->return_value, target, rep_name);
    return tree;
}

static void apply_block_cse(ASTNode* block) {
    if (!block || block->type != AST_BLOCK || !block->statements) return;
    ASTNode* s1 = block->statements;
    while (s1 != NULL) {
        const char* cand_name = NULL;
        ASTNode* cand_expr = NULL;

        if (s1->type == AST_VAR_DECLARATION && s1->name && s1->init_value) {
            cand_name = s1->name;
            cand_expr = s1->init_value;
        } else if (s1->type == AST_EXPR_STATEMENT && s1->expr && s1->expr->type == AST_ASSIGNMENT &&
                   s1->expr->left && s1->expr->left->type == AST_IDENTIFIER && s1->expr->init_value) {
            cand_name = s1->expr->left->name;
            cand_expr = s1->expr->init_value;
        }

        if (cand_name != NULL && cand_expr != NULL && is_pure_expression(cand_expr) &&
            (cand_expr->type == AST_BINARY_EXPR || cand_expr->type == AST_UNARY_EXPR ||
             cand_expr->type == AST_MEMBER_EXPR || cand_expr->type == AST_INDEX_EXPR)) {

            const char* mut_names[32];
            int mut_cnt = 0;
            ASTNode* s2 = s1->next;
            while (s2 != NULL) {
                mut_cnt = 0;
                collect_mutated_vars(s2, mut_names, &mut_cnt, 32);
                if (expr_uses_any_var(cand_expr, mut_names, mut_cnt)) {
                    break;
                }
                for (int m = 0; m < mut_cnt; m++) {
                    if (strcmp(mut_names[m], cand_name) == 0) {
                        s2 = NULL;
                        break;
                    }
                }
                if (s2 == NULL) break;

                if (s2->type == AST_VAR_DECLARATION && s2->init_value) {
                    if (are_expressions_equivalent(s2->init_value, cand_expr)) {
                        s2->init_value = clone_identifier_node(cand_name, s2->line);
                        cse_eliminations++;
                        folded_constants++;
                    } else {
                        s2->init_value = replace_subexpr(s2->init_value, cand_expr, cand_name);
                    }
                } else if (s2->type == AST_EXPR_STATEMENT && s2->expr) {
                    s2->expr = replace_subexpr(s2->expr, cand_expr, cand_name);
                } else if (s2->type == AST_RETURN_STATEMENT && s2->return_value) {
                    if (are_expressions_equivalent(s2->return_value, cand_expr)) {
                        s2->return_value = clone_identifier_node(cand_name, s2->line);
                        cse_eliminations++;
                        folded_constants++;
                    } else {
                        s2->return_value = replace_subexpr(s2->return_value, cand_expr, cand_name);
                    }
                } else if (s2->type == AST_IF && s2->expr) {
                    s2->expr = replace_subexpr(s2->expr, cand_expr, cand_name);
                } else if (s2->type == AST_WHILE && s2->expr) {
                    s2->expr = replace_subexpr(s2->expr, cand_expr, cand_name);
                }

                s2 = s2->next;
            }
        }
        s1 = s1->next;
    }
}

// -------------------------------------------------------------
// Loop Unrolling (Desenroscado completo de bucles <= 16 iteraciones)
// -------------------------------------------------------------
static int node_contains_control_flow(ASTNode* node) {
    if (!node) return 0;
    if (node->type == AST_BREAK || node->type == AST_CONTINUE || node->type == AST_RETURN_STATEMENT) return 1;
    if (node_contains_control_flow(node->left)) return 1;
    if (node_contains_control_flow(node->right)) return 1;
    if (node_contains_control_flow(node->expr)) return 1;
    if (node_contains_control_flow(node->init_value)) return 1;
    if (node_contains_control_flow(node->update_expr)) return 1;
    if (node_contains_control_flow(node->body)) return 1;
    if (node_contains_control_flow(node->else_branch)) return 1;
    if (node_contains_control_flow(node->statements)) return 1;
    if (node_contains_control_flow(node->args)) return 1;
    if (node_contains_control_flow(node->next)) return 1;
    return 0;
}

static ASTNode* clone_and_substitute_var(ASTNode* node, const char* var_name, long long val) {
    if (!node) return NULL;
    if (node->type == AST_IDENTIFIER && node->name && strcmp(node->name, var_name) == 0) {
        return make_number_node((int)val, node->line);
    }
    ASTNode* c = create_ast_node(node->type, node->line);
    c->column = node->column;
    c->op = node->op;
    strncpy(c->op_str, node->op_str, sizeof(c->op_str) - 1);
    c->int_value = node->int_value;
    c->double_value = node->double_value;
    c->array_size = node->array_size;
    c->is_float = node->is_float;
    c->is_double = node->is_double;
    c->is_64bit = node->is_64bit;
    c->is_unsigned = node->is_unsigned;
    c->is_array = node->is_array;
    c->is_const = node->is_const;
    if (node->name) c->name = strdup(node->name);
    if (node->type_name) c->type_name = strdup(node->type_name);
    if (node->string_value) c->string_value = strdup(node->string_value);

    if ((c->type == AST_ASSIGNMENT || c->type == AST_COMPOUND_ASSIGNMENT) &&
        node->left && node->left->type == AST_IDENTIFIER && strcmp(node->left->name, var_name) == 0) {
        c->left = clone_expr_node(node->left);
        c->init_value = clone_and_substitute_var(node->init_value, var_name, val);
        return c;
    }

    c->left = clone_and_substitute_var(node->left, var_name, val);
    c->right = clone_and_substitute_var(node->right, var_name, val);
    c->expr = clone_and_substitute_var(node->expr, var_name, val);
    c->init_value = clone_and_substitute_var(node->init_value, var_name, val);
    c->update_expr = clone_and_substitute_var(node->update_expr, var_name, val);
    c->return_value = clone_and_substitute_var(node->return_value, var_name, val);
    c->args = clone_and_substitute_var(node->args, var_name, val);
    c->body = clone_and_substitute_var(node->body, var_name, val);
    c->statements = clone_and_substitute_var(node->statements, var_name, val);
    c->next = clone_and_substitute_var(node->next, var_name, val);
    return c;
}

static ASTNode* try_unroll_for_loop(ASTNode* node) {
    if (!node || node->type != AST_FOR) return NULL;
    if (node->is_unrolled) return NULL;
    if (!node->init_value || !node->expr || !node->update_expr || !node->body) return NULL;
    if (node_contains_control_flow(node->body)) return NULL;

    const char* loop_var = NULL;
    long long c_start = 0;
    int is_decl = 0;

    if (node->init_value->type == AST_VAR_DECLARATION) {
        if (node->init_value->name && node->init_value->init_value && node->init_value->init_value->type == AST_NUMBER) {
            loop_var = node->init_value->name;
            c_start = node->init_value->init_value->int_value;
            is_decl = 1;
        } else {
            return NULL;
        }
    } else if (node->init_value->type == AST_ASSIGNMENT) {
        if (node->init_value->left && node->init_value->left->type == AST_IDENTIFIER &&
            node->init_value->init_value && node->init_value->init_value->type == AST_NUMBER) {
            loop_var = node->init_value->left->name;
            c_start = node->init_value->init_value->int_value;
        } else {
            return NULL;
        }
    } else {
        return NULL;
    }

    if (!loop_var) return NULL;

    if (node->expr->type != AST_BINARY_EXPR) return NULL;
    if (!node->expr->left || node->expr->left->type != AST_IDENTIFIER || strcmp(node->expr->left->name, loop_var) != 0) return NULL;
    if (!node->expr->right || node->expr->right->type != AST_NUMBER) return NULL;

    long long c_end = node->expr->right->int_value;
    long long iters = 0;
    if (node->expr->op == '<') {
        iters = c_end - c_start;
    } else if (node->expr->op == 'L' || (node->expr->op_str[0] == '<' && node->expr->op_str[1] == '=')) {
        iters = (c_end - c_start) + 1;
    } else {
        return NULL;
    }

    if (iters <= 0 || iters > 16) return NULL;

    ASTNode* up = node->update_expr;
    int step_ok = 0;
    if (up->type == AST_INC_DEC) {
        if (up->left && up->left->type == AST_IDENTIFIER && strcmp(up->left->name, loop_var) == 0) {
            if (strstr(up->op_str, "++") != NULL) step_ok = 1;
        }
    } else if (up->type == AST_COMPOUND_ASSIGNMENT) {
        if (up->left && up->left->type == AST_IDENTIFIER && strcmp(up->left->name, loop_var) == 0 && strcmp(up->op_str, "+=") == 0) {
            if (up->init_value && up->init_value->type == AST_NUMBER && up->init_value->int_value == 1) step_ok = 1;
        }
    } else if (up->type == AST_ASSIGNMENT) {
        if (up->left && up->left->type == AST_IDENTIFIER && strcmp(up->left->name, loop_var) == 0) {
            if (up->init_value && up->init_value->type == AST_BINARY_EXPR && up->init_value->op == '+') {
                if (up->init_value->left && up->init_value->left->type == AST_IDENTIFIER && strcmp(up->init_value->left->name, loop_var) == 0 &&
                    up->init_value->right && up->init_value->right->type == AST_NUMBER && up->init_value->right->int_value == 1) {
                    step_ok = 1;
                }
            }
        }
    }
    if (!step_ok) return NULL;

    const char* mut_names[32];
    int mut_cnt = 0;
    collect_mutated_vars(node->body, mut_names, &mut_cnt, 32);
    for (int m = 0; m < mut_cnt; m++) {
        if (strcmp(mut_names[m], loop_var) == 0) return NULL;
    }

    ASTNode* block = create_ast_node(AST_BLOCK, node->line);
    ASTNode* last_stmt = NULL;

    if (is_decl) {
        ASTNode* decl = clone_expr_node(node->init_value);
        decl->is_unrolled = 1;
        block->statements = decl;
        last_stmt = decl;
    }

    for (long long i = 0; i < iters; i++) {
        long long current_val = c_start + i;
        ASTNode* iter_body = NULL;
        if (node->body->type == AST_BLOCK && node->body->statements) {
            iter_body = clone_and_substitute_var(node->body->statements, loop_var, current_val);
        } else {
            iter_body = clone_and_substitute_var(node->body, loop_var, current_val);
        }

        if (iter_body != NULL) {
            if (block->statements == NULL) {
                block->statements = iter_body;
                last_stmt = iter_body;
            } else if (last_stmt != NULL) {
                last_stmt->next = iter_body;
            }
            while (last_stmt != NULL && last_stmt->next != NULL) {
                last_stmt = last_stmt->next;
            }
        }
    }

    ASTNode* final_assign = create_ast_node(AST_ASSIGNMENT, node->line);
    final_assign->left = clone_identifier_node(loop_var, node->line);
    final_assign->init_value = make_number_node((int)(c_start + iters), node->line);
    ASTNode* final_stmt = create_ast_node(AST_EXPR_STATEMENT, node->line);
    final_stmt->expr = final_assign;

    if (block->statements == NULL) {
        block->statements = final_stmt;
    } else if (last_stmt != NULL) {
        last_stmt->next = final_stmt;
    }

    unrolled_loops++;
    block->is_unrolled = 1;
    return block;
}

// -------------------------------------------------------------
// Compile-Time Function Evaluation (CTFE / constexpr)
// -------------------------------------------------------------
typedef struct {
    int is_float;
    long long int_val;
    double dbl_val;
    int is_valid;
} CTFEValue;

typedef struct {
    char name[64];
    CTFEValue val;
} CTFEVar;

typedef struct {
    CTFEVar vars[64];
    int count;
} CTFEEnv;

static CTFEValue ctfe_eval_expr(ASTNode* expr, CTFEEnv* env, int* steps, int max_steps);
static int ctfe_exec_block(ASTNode* block, CTFEEnv* env, CTFEValue* ret_val, int* returned, int* steps, int max_steps);

static int ctfe_exec_stmt(ASTNode* stmt, CTFEEnv* env, CTFEValue* ret_val, int* returned, int* steps, int max_steps) {
    if (!stmt || *returned || *steps >= max_steps) return 0;
    (*steps)++;

    if (stmt->type == AST_BLOCK) {
        return ctfe_exec_block(stmt, env, ret_val, returned, steps, max_steps);
    }

    if (stmt->type == AST_VAR_DECLARATION && stmt->name) {
        CTFEValue v = {0, 0, 0.0, 1};
        if (stmt->init_value) {
            v = ctfe_eval_expr(stmt->init_value, env, steps, max_steps);
            if (!v.is_valid) return 0;
        }
        for (int i = 0; i < env->count; i++) {
            if (strcmp(env->vars[i].name, stmt->name) == 0) {
                env->vars[i].val = v;
                return 1;
            }
        }
        if (env->count < 64) {
            strncpy(env->vars[env->count].name, stmt->name, 63);
            env->vars[env->count].name[63] = '\0';
            env->vars[env->count].val = v;
            env->count++;
            return 1;
        }
        return 0;
    }

    if (stmt->type == AST_ASSIGNMENT || (stmt->type == AST_EXPR_STATEMENT && stmt->expr && stmt->expr->type == AST_ASSIGNMENT)) {
        ASTNode* asgn = (stmt->type == AST_ASSIGNMENT) ? stmt : stmt->expr;
        if (asgn->left && asgn->left->type == AST_IDENTIFIER && asgn->left->name && asgn->init_value) {
            CTFEValue v = ctfe_eval_expr(asgn->init_value, env, steps, max_steps);
            if (!v.is_valid) return 0;
            for (int i = 0; i < env->count; i++) {
                if (strcmp(env->vars[i].name, asgn->left->name) == 0) {
                    env->vars[i].val = v;
                    return 1;
                }
            }
        }
        return 0;
    }

    if (stmt->type == AST_COMPOUND_ASSIGNMENT || (stmt->type == AST_EXPR_STATEMENT && stmt->expr && stmt->expr->type == AST_COMPOUND_ASSIGNMENT)) {
        ASTNode* asgn = (stmt->type == AST_COMPOUND_ASSIGNMENT) ? stmt : stmt->expr;
        if (asgn->left && asgn->left->type == AST_IDENTIFIER && asgn->left->name && asgn->init_value) {
            CTFEValue rhs = ctfe_eval_expr(asgn->init_value, env, steps, max_steps);
            if (!rhs.is_valid) return 0;
            for (int i = 0; i < env->count; i++) {
                if (strcmp(env->vars[i].name, asgn->left->name) == 0) {
                    if (strcmp(asgn->op_str, "+=") == 0) env->vars[i].val.int_val += rhs.int_val;
                    else if (strcmp(asgn->op_str, "-=") == 0) env->vars[i].val.int_val -= rhs.int_val;
                    else if (strcmp(asgn->op_str, "*=") == 0) env->vars[i].val.int_val *= rhs.int_val;
                    else if (strcmp(asgn->op_str, "/=") == 0 && rhs.int_val != 0) env->vars[i].val.int_val /= rhs.int_val;
                    else return 0;
                    return 1;
                }
            }
        }
        return 0;
    }

    if (stmt->type == AST_INC_DEC || (stmt->type == AST_EXPR_STATEMENT && stmt->expr && stmt->expr->type == AST_INC_DEC)) {
        ASTNode* id = (stmt->type == AST_INC_DEC) ? stmt : stmt->expr;
        if (id->left && id->left->type == AST_IDENTIFIER && id->left->name) {
            for (int i = 0; i < env->count; i++) {
                if (strcmp(env->vars[i].name, id->left->name) == 0) {
                    if (strstr(id->op_str, "++")) env->vars[i].val.int_val++;
                    else env->vars[i].val.int_val--;
                    return 1;
                }
            }
        }
        return 0;
    }

    if (stmt->type == AST_IF) {
        CTFEValue cond = ctfe_eval_expr(stmt->expr, env, steps, max_steps);
        if (!cond.is_valid) return 0;
        int is_true = cond.is_float ? (cond.dbl_val != 0.0) : (cond.int_val != 0);
        if (is_true) {
            return ctfe_exec_stmt(stmt->body, env, ret_val, returned, steps, max_steps);
        } else if (stmt->else_branch) {
            return ctfe_exec_stmt(stmt->else_branch, env, ret_val, returned, steps, max_steps);
        }
        return 1;
    }

    if (stmt->type == AST_WHILE) {
        while (*steps < max_steps && !(*returned)) {
            CTFEValue cond = ctfe_eval_expr(stmt->expr, env, steps, max_steps);
            if (!cond.is_valid) return 0;
            int is_true = cond.is_float ? (cond.dbl_val != 0.0) : (cond.int_val != 0);
            if (!is_true) break;
            if (!ctfe_exec_stmt(stmt->body, env, ret_val, returned, steps, max_steps)) return 0;
        }
        return (*steps < max_steps);
    }

    if (stmt->type == AST_FOR) {
        if (stmt->init_value && !ctfe_exec_stmt(stmt->init_value, env, ret_val, returned, steps, max_steps)) return 0;
        while (*steps < max_steps && !(*returned)) {
            if (stmt->expr) {
                CTFEValue cond = ctfe_eval_expr(stmt->expr, env, steps, max_steps);
                if (!cond.is_valid) return 0;
                int is_true = cond.is_float ? (cond.dbl_val != 0.0) : (cond.int_val != 0);
                if (!is_true) break;
            }
            if (!ctfe_exec_stmt(stmt->body, env, ret_val, returned, steps, max_steps)) return 0;
            if (stmt->update_expr && !ctfe_exec_stmt(stmt->update_expr, env, ret_val, returned, steps, max_steps)) return 0;
        }
        return (*steps < max_steps);
    }

    if (stmt->type == AST_RETURN_STATEMENT) {
        if (stmt->return_value) {
            *ret_val = ctfe_eval_expr(stmt->return_value, env, steps, max_steps);
            if (!ret_val->is_valid) return 0;
        } else {
            ret_val->is_valid = 1;
            ret_val->int_val = 0;
            ret_val->is_float = 0;
        }
        *returned = 1;
        return 1;
    }

    if (stmt->type == AST_EXPR_STATEMENT) {
        CTFEValue v = ctfe_eval_expr(stmt->expr, env, steps, max_steps);
        return v.is_valid;
    }

    return 0;
}

static int ctfe_exec_block(ASTNode* block, CTFEEnv* env, CTFEValue* ret_val, int* returned, int* steps, int max_steps) {
    if (!block) return 1;
    ASTNode* s = (block->type == AST_BLOCK) ? block->statements : block;
    while (s != NULL && !(*returned) && *steps < max_steps) {
        if (!ctfe_exec_stmt(s, env, ret_val, returned, steps, max_steps)) return 0;
        s = s->next;
    }
    return (*steps < max_steps);
}

static CTFEValue ctfe_eval_expr(ASTNode* expr, CTFEEnv* env, int* steps, int max_steps) {
    CTFEValue inv = {0, 0, 0.0, 0};
    if (!expr || *steps >= max_steps) return inv;
    (*steps)++;

    if (expr->type == AST_NUMBER) {
        CTFEValue v = {0, expr->int_value, (double)expr->int_value, 1};
        return v;
    }
    if (expr->type == AST_BOOLEAN) {
        CTFEValue v = {0, expr->int_value ? 1 : 0, expr->int_value ? 1.0 : 0.0, 1};
        return v;
    }
    if (expr->type == AST_FLOAT_LITERAL) {
        CTFEValue v = {1, (long long)expr->double_value, expr->double_value, 1};
        return v;
    }
    if (expr->type == AST_IDENTIFIER && expr->name) {
        for (int i = 0; i < env->count; i++) {
            if (strcmp(env->vars[i].name, expr->name) == 0) {
                return env->vars[i].val;
            }
        }
        return inv;
    }
    if (expr->type == AST_UNARY_EXPR && expr->left) {
        CTFEValue sub = ctfe_eval_expr(expr->left, env, steps, max_steps);
        if (!sub.is_valid) return inv;
        if (expr->op == '-') {
            sub.int_val = -sub.int_val;
            sub.dbl_val = -sub.dbl_val;
            return sub;
        } else if (expr->op == '!') {
            sub.int_val = !sub.int_val;
            sub.dbl_val = !sub.dbl_val;
            sub.is_float = 0;
            return sub;
        } else if (expr->op == '~') {
            sub.int_val = ~sub.int_val;
            sub.is_float = 0;
            return sub;
        } else if (expr->op == '+') {
            return sub;
        }
        return inv;
    }
    if (expr->type == AST_BINARY_EXPR && expr->left && expr->right) {
        CTFEValue l = ctfe_eval_expr(expr->left, env, steps, max_steps);
        CTFEValue r = ctfe_eval_expr(expr->right, env, steps, max_steps);
        if (!l.is_valid || !r.is_valid) return inv;

        CTFEValue res = {0, 0, 0.0, 1};
        if (l.is_float || r.is_float) {
            res.is_float = 1;
            double a = l.is_float ? l.dbl_val : (double)l.int_val;
            double b = r.is_float ? r.dbl_val : (double)r.int_val;
            if (expr->op == '+') res.dbl_val = a + b;
            else if (expr->op == '-') res.dbl_val = a - b;
            else if (expr->op == '*') res.dbl_val = a * b;
            else if (expr->op == '/') { if (b == 0.0) return inv; res.dbl_val = a / b; }
            else if (expr->op == '<') { res.is_float = 0; res.int_val = (a < b); }
            else if (expr->op == '>') { res.is_float = 0; res.int_val = (a > b); }
            else if (expr->op == 'L' || (expr->op_str[0] == '<' && expr->op_str[1] == '=')) { res.is_float = 0; res.int_val = (a <= b); }
            else if (expr->op == 'G' || (expr->op_str[0] == '>' && expr->op_str[1] == '=')) { res.is_float = 0; res.int_val = (a >= b); }
            else if (expr->op == 'E' || (expr->op_str[0] == '=' && expr->op_str[1] == '=')) { res.is_float = 0; res.int_val = (a == b); }
            else if (expr->op == 'N' || (expr->op_str[0] == '!' && expr->op_str[1] == '=')) { res.is_float = 0; res.int_val = (a != b); }
            else return inv;
            res.int_val = (long long)res.dbl_val;
            return res;
        }

        long long a = l.int_val;
        long long b = r.int_val;
        if (expr->op == '+') res.int_val = a + b;
        else if (expr->op == '-') res.int_val = a - b;
        else if (expr->op == '*') res.int_val = a * b;
        else if (expr->op == '/') { if (b == 0) return inv; res.int_val = a / b; }
        else if (expr->op == '%') { if (b == 0) return inv; res.int_val = a % b; }
        else if (expr->op == '&') res.int_val = a & b;
        else if (expr->op == '|') res.int_val = a | b;
        else if (expr->op == '^') res.int_val = a ^ b;
        else if (expr->op == '<') res.int_val = (a < b);
        else if (expr->op == '>') res.int_val = (a > b);
        else if (expr->op == 'L' || strcmp(expr->op_str, "<=") == 0) res.int_val = (a <= b);
        else if (expr->op == 'G' || strcmp(expr->op_str, ">=") == 0) res.int_val = (a >= b);
        else if (expr->op == 'E' || strcmp(expr->op_str, "==") == 0) res.int_val = (a == b);
        else if (expr->op == 'N' || strcmp(expr->op_str, "!=") == 0) res.int_val = (a != b);
        else if (expr->op == 'A' || strcmp(expr->op_str, "&&") == 0) res.int_val = (a && b);
        else if (expr->op == 'O' || strcmp(expr->op_str, "||") == 0) res.int_val = (a || b);
        else if (strcmp(expr->op_str, "<<") == 0) res.int_val = (a << b);
        else if (strcmp(expr->op_str, ">>") == 0) res.int_val = (a >> b);
        else return inv;

        res.dbl_val = (double)res.int_val;
        return res;
    }
    if (expr->type == AST_TERNARY && expr->expr && expr->left && expr->right) {
        CTFEValue c = ctfe_eval_expr(expr->expr, env, steps, max_steps);
        if (!c.is_valid) return inv;
        int is_true = c.is_float ? (c.dbl_val != 0.0) : (c.int_val != 0);
        return is_true ? ctfe_eval_expr(expr->left, env, steps, max_steps) : ctfe_eval_expr(expr->right, env, steps, max_steps);
    }
    if (expr->type == AST_CALL_EXPR && expr->callee && expr->callee->type == AST_IDENTIFIER && expr->callee->name) {
        static int ctfe_call_depth = 0;
        const char* fname = expr->callee->name;
        if (ctfe_call_depth >= 32) return inv;
        OptInlineFunc* cand = opt_inline_funcs;
        while (cand != NULL) {
            if (strcmp(cand->name, fname) == 0) break;
            cand = cand->next;
        }
        if (cand == NULL || cand->func_node == NULL) return inv;

        CTFEEnv call_env;
        call_env.count = 0;
        ASTNode* arg = expr->args;
        int pidx = 0;
        while (arg != NULL && pidx < cand->param_count) {
            CTFEValue av = ctfe_eval_expr(arg, env, steps, max_steps);
            if (!av.is_valid) return inv;
            strncpy(call_env.vars[pidx].name, cand->param_names[pidx], 63);
            call_env.vars[pidx].name[63] = '\0';
            call_env.vars[pidx].val = av;
            call_env.count++;
            pidx++;
            arg = arg->next;
        }
        if (pidx != cand->param_count || arg != NULL) return inv;

        ctfe_call_depth++;
        CTFEValue call_ret = {0, 0, 0.0, 0};
        int returned = 0;
        int ok = ctfe_exec_block(cand->func_node->body, &call_env, &call_ret, &returned, steps, max_steps);
        ctfe_call_depth--;
        if (ok && returned && call_ret.is_valid) {
            return call_ret;
        }
    }
    return inv;
}

static ASTNode* try_ctfe_evaluate_call(ASTNode* call_node) {
    if (!call_node || call_node->type != AST_CALL_EXPR || !call_node->callee || call_node->callee->type != AST_IDENTIFIER || !call_node->callee->name) return NULL;
    CTFEEnv env;
    env.count = 0;
    int steps = 0;
    CTFEValue v = ctfe_eval_expr(call_node, &env, &steps, 50000);
    if (v.is_valid) {
        if (v.is_float) {
            return make_float_node(v.dbl_val, 1, call_node->line);
        } else {
            return make_number_node((int)v.int_val, call_node->line);
        }
    }
    return NULL;
}

// -------------------------------------------------------------
// Auto-Vectorización SIMD (Transformación de bucles canónicos)
// -------------------------------------------------------------
static ASTNode* try_vectorize_for_loop(ASTNode* node) {
    if (!node || node->type != AST_FOR) return NULL;
    if (node->is_unrolled) return NULL;
    if (!node->init_value || !node->expr || !node->update_expr || !node->body) return NULL;

    const char* loop_var = NULL;
    long long c_start = 0;

    if (node->init_value->type == AST_VAR_DECLARATION) {
        if (node->init_value->name && node->init_value->init_value && node->init_value->init_value->type == AST_NUMBER) {
            loop_var = node->init_value->name;
            c_start = node->init_value->init_value->int_value;
        } else {
            return NULL;
        }
    } else if (node->init_value->type == AST_ASSIGNMENT) {
        if (node->init_value->left && node->init_value->left->type == AST_IDENTIFIER &&
            node->init_value->init_value && node->init_value->init_value->type == AST_NUMBER) {
            loop_var = node->init_value->left->name;
            c_start = node->init_value->init_value->int_value;
        } else {
            return NULL;
        }
    } else {
        return NULL;
    }

    if (!loop_var || c_start != 0) return NULL;

    if (node->expr->type != AST_BINARY_EXPR) return NULL;
    if (!node->expr->left || node->expr->left->type != AST_IDENTIFIER || strcmp(node->expr->left->name, loop_var) != 0) return NULL;
    if (!node->expr->right) return NULL;

    ASTNode* bound_node = node->expr->right;
    if (bound_node->type == AST_NUMBER && bound_node->int_value <= 16) return NULL;

    ASTNode* up = node->update_expr;
    int step_ok = 0;
    if (up->type == AST_INC_DEC) {
        if (up->left && up->left->type == AST_IDENTIFIER && strcmp(up->left->name, loop_var) == 0) {
            if (strstr(up->op_str, "++") != NULL) step_ok = 1;
        }
    } else if (up->type == AST_COMPOUND_ASSIGNMENT) {
        if (up->left && up->left->type == AST_IDENTIFIER && strcmp(up->left->name, loop_var) == 0 && strcmp(up->op_str, "+=") == 0) {
            if (up->init_value && up->init_value->type == AST_NUMBER && up->init_value->int_value == 1) step_ok = 1;
        }
    }
    if (!step_ok) return NULL;

    if (node->body->type != AST_BLOCK || node->body->statements == NULL) return NULL;
    ASTNode* stmt = node->body->statements;
    if (stmt->next != NULL) return NULL;

    ASTNode* asgn = NULL;
    if (stmt->type == AST_ASSIGNMENT) asgn = stmt;
    else if (stmt->type == AST_EXPR_STATEMENT && stmt->expr && stmt->expr->type == AST_ASSIGNMENT) asgn = stmt->expr;
    if (!asgn || !asgn->left || asgn->left->type != AST_INDEX_EXPR) return NULL;

    ASTNode* dest_arr = asgn->left->left;
    ASTNode* dest_idx = asgn->left->expr;
    if (!dest_arr || dest_arr->type != AST_IDENTIFIER || !dest_idx || dest_idx->type != AST_IDENTIFIER) return NULL;
    if (strcmp(dest_idx->name, loop_var) != 0) return NULL;

    ASTNode* init = asgn->init_value;
    if (!init) return NULL;

    const char* simd_func = NULL;
    ASTNode* arg1 = NULL;
    ASTNode* arg2 = NULL;
    ASTNode* arg3 = NULL;
    ASTNode* arg4 = NULL;

    if (init->type == AST_BINARY_EXPR && init->left && init->right &&
        init->left->type == AST_INDEX_EXPR && init->right->type == AST_INDEX_EXPR) {
        ASTNode* l_arr = init->left->left;
        ASTNode* l_idx = init->left->expr;
        ASTNode* r_arr = init->right->left;
        ASTNode* r_idx = init->right->expr;

        if (l_arr && l_arr->type == AST_IDENTIFIER && l_idx && l_idx->type == AST_IDENTIFIER && strcmp(l_idx->name, loop_var) == 0 &&
            r_arr && r_arr->type == AST_IDENTIFIER && r_idx && r_idx->type == AST_IDENTIFIER && strcmp(r_idx->name, loop_var) == 0) {
            if (init->op == '+') simd_func = "simd_add_i32";
            else if (init->op == '-') simd_func = "simd_sub_i32";
            else if (init->op == '*') simd_func = "simd_mul_i32";

            if (simd_func != NULL) {
                arg1 = clone_expr_node(l_arr);
                arg2 = clone_expr_node(r_arr);
                arg3 = clone_expr_node(dest_arr);
                arg4 = clone_expr_node(bound_node);
            }
        }
    } else if (is_pure_expression(init) && !expr_uses_any_var(init, &loop_var, 1)) {
        simd_func = "simd_set_i32";
        arg1 = clone_expr_node(dest_arr);
        arg2 = clone_expr_node(init);
        arg3 = clone_expr_node(bound_node);
        arg4 = NULL;
    }

    if (simd_func == NULL) return NULL;

    ASTNode* call = create_ast_node(AST_CALL_EXPR, node->line);
    call->callee = create_ast_node(AST_IDENTIFIER, node->line);
    call->callee->name = strdup(simd_func);

    if (arg4 != NULL) {
        call->args = arg1;
        arg1->next = arg2;
        arg2->next = arg3;
        arg3->next = arg4;
        arg4->next = NULL;
    } else {
        call->args = arg1;
        arg1->next = arg2;
        arg2->next = arg3;
        arg3->next = NULL;
    }

    ASTNode* stmt_call = create_ast_node(AST_EXPR_STATEMENT, node->line);
    stmt_call->expr = call;
    stmt_call->is_unrolled = 1;
    folded_constants++;
    return stmt_call;
}

// -------------------------------------------------------------
// Escape Analysis (Análisis de Escape y Promoción al Stack Frame)
// -------------------------------------------------------------
static int is_call_to_malloc(ASTNode* node, int* out_size) {
    if (!node || node->type != AST_CALL_EXPR) return 0;
    const char* fname = NULL;
    if (node->name) fname = node->name;
    else if (node->callee && node->callee->name) fname = node->callee->name;
    if (!fname) return 0;

    if (strcmp(fname, "malloc") == 0 || strcmp(fname, "fundamental::malloc") == 0) {
        if (node->args != NULL) {
            if (node->args->type == AST_NUMBER && node->args->int_value > 0 && node->args->int_value <= 4096) {
                *out_size = (int)node->args->int_value;
                return 1;
            }
            if (node->args->type == AST_SIZEOF) {
                int sz = 4;
                if (node->args->type_name) {
                    if (strstr(node->args->type_name, "64") || strstr(node->args->type_name, "double") || strstr(node->args->type_name, "*")) sz = 8;
                    else if (strstr(node->args->type_name, "char") || strstr(node->args->type_name, "int8")) sz = 1;
                    else sz = 4;
                }
                *out_size = sz;
                return 1;
            }
            if (node->args->type == AST_BINARY_EXPR && node->args->op == '*') {
                if (node->args->left && node->args->left->type == AST_NUMBER &&
                    node->args->right && node->args->right->type == AST_NUMBER) {
                    long long total = node->args->left->int_value * node->args->right->int_value;
                    if (total > 0 && total <= 4096) {
                        *out_size = (int)total;
                        return 1;
                    }
                }
            }
        }
    } else if (strcmp(fname, "calloc") == 0 || strcmp(fname, "fundamental::calloc") == 0) {
        if (node->args != NULL && node->args->next != NULL) {
            if (node->args->type == AST_NUMBER && node->args->next->type == AST_NUMBER) {
                long long total = node->args->int_value * node->args->next->int_value;
                if (total > 0 && total <= 4096) {
                    *out_size = (int)total;
                    return 1;
                }
            }
        }
    }
    return 0;
}

static int check_escapes(ASTNode* node, const char* var_name) {
    if (!node || !var_name) return 0;

    if (node->type == AST_RETURN_STATEMENT) {
        if (node->return_value && expr_uses_any_var(node->return_value, &var_name, 1)) {
            return 1;
        }
    }

    if (node->type == AST_CALL_EXPR) {
        const char* callee_name = NULL;
        if (node->name) callee_name = node->name;
        else if (node->callee && node->callee->name) callee_name = node->callee->name;
        int is_safe_func = 0;
        if (callee_name != NULL) {
            if (strcmp(callee_name, "free") == 0 || strcmp(callee_name, "fundamental::free") == 0 ||
                strcmp(callee_name, "memset") == 0 || strcmp(callee_name, "fundamental::memset") == 0 ||
                strcmp(callee_name, "memcpy") == 0 || strcmp(callee_name, "fundamental::memcpy") == 0 ||
                strcmp(callee_name, "print") == 0 || strcmp(callee_name, "fundamental::print") == 0 ||
                strcmp(callee_name, "println") == 0 || strcmp(callee_name, "fundamental::println") == 0 ||
                strncmp(callee_name, "__builtin_simd", 14) == 0) {
                is_safe_func = 1;
            }
        }
        if (!is_safe_func) {
            if (node->args && expr_uses_any_var(node->args, &var_name, 1)) {
                return 1;
            }
        }
    }

    if (node->type == AST_ASSIGNMENT || node->type == AST_COMPOUND_ASSIGNMENT) {
        if (node->left && node->left->type != AST_IDENTIFIER) {
            if (node->init_value && expr_uses_any_var(node->init_value, &var_name, 1)) {
                return 1;
            }
        } else if (node->left && node->left->type == AST_IDENTIFIER) {
            if (strcmp(node->left->name, var_name) != 0) {
                if (node->init_value && expr_uses_any_var(node->init_value, &var_name, 1)) {
                    return 1;
                }
            }
        }
    }

    if (node->type == AST_UNARY_EXPR && node->op == '&') {
        if (node->left && node->left->type == AST_IDENTIFIER && strcmp(node->left->name, var_name) == 0) {
            return 1;
        }
    }

    if (check_escapes(node->left, var_name)) return 1;
    if (check_escapes(node->right, var_name)) return 1;
    if (check_escapes(node->expr, var_name)) return 1;
    if (check_escapes(node->init_value, var_name)) return 1;
    if (check_escapes(node->update_expr, var_name)) return 1;
    if (check_escapes(node->body, var_name)) return 1;
    if (check_escapes(node->else_branch, var_name)) return 1;
    if (check_escapes(node->statements, var_name)) return 1;
    if (check_escapes(node->args, var_name)) return 1;
    if (check_escapes(node->next, var_name)) return 1;

    return 0;
}

static void eliminate_free_calls(ASTNode* node, const char* var_name) {
    if (!node || !var_name) return;
    if (node->type == AST_EXPR_STATEMENT && node->expr && node->expr->type == AST_CALL_EXPR) {
        ASTNode* call = node->expr;
        const char* callee = call->name ? call->name : (call->callee ? call->callee->name : NULL);
        if (callee && (strcmp(callee, "free") == 0 || strcmp(callee, "fundamental::free") == 0)) {
            if (call->args && call->args->type == AST_IDENTIFIER && call->args->name && strcmp(call->args->name, var_name) == 0) {
                node->expr = make_number_node(0, node->line);
                folded_constants++;
                return;
            }
        }
    }
    eliminate_free_calls(node->left, var_name);
    eliminate_free_calls(node->right, var_name);
    eliminate_free_calls(node->expr, var_name);
    eliminate_free_calls(node->init_value, var_name);
    eliminate_free_calls(node->update_expr, var_name);
    eliminate_free_calls(node->body, var_name);
    eliminate_free_calls(node->else_branch, var_name);
    eliminate_free_calls(node->statements, var_name);
    eliminate_free_calls(node->args, var_name);
    eliminate_free_calls(node->next, var_name);
}

static void run_escape_analysis_on_func(ASTNode* func) {
    if (!func || func->type != AST_FUNCTION_DECLARATION || !func->body) return;
    ASTNode* block = func->body;
    if (block->type != AST_BLOCK || !block->statements) return;

    ASTNode* s = block->statements;
    while (s != NULL) {
        if (s->type == AST_VAR_DECLARATION && s->name && s->init_value && s->is_stack_promoted == 0) {
            int alloc_size = 0;
            if (is_call_to_malloc(s->init_value, &alloc_size)) {
                if (!check_escapes(func->body, s->name)) {
                    s->is_stack_promoted = 1;
                    s->stack_promoted_size = alloc_size;
                    escape_promotions++;
                    eliminate_free_calls(func->body, s->name);
                }
            }
        }
        s = s->next;
    }
}

static void run_escape_analysis(ASTNode* root) {
    ASTNode* curr = root;
    while (curr != NULL) {
        if (curr->type == AST_FUNCTION_DECLARATION) {
            run_escape_analysis_on_func(curr);
        } else if (curr->type == AST_PROGRAM || curr->type == AST_NAMESPACE || curr->type == AST_CLASS || curr->type == AST_TRAIT) {
            if (curr->children) run_escape_analysis(curr->children);
            if (curr->body) run_escape_analysis(curr->body);
        }
        curr = curr->next;
    }
}

static ASTNode* optimize_ast_single_pass(ASTNode* root);

static ASTNode* optimize_node(ASTNode* node) {
    if (!node) return NULL;

    // Primero optimizamos recursivamente hijos y campos
    if (node->children) node->children = optimize_ast_single_pass(node->children);
    if (node->fields) node->fields = optimize_ast_single_pass(node->fields);
    if (node->params) node->params = optimize_ast_single_pass(node->params);
    if (node->body) node->body = optimize_node(node->body);
    if (node->else_branch) node->else_branch = optimize_node(node->else_branch);
    if (node->statements) node->statements = optimize_ast_single_pass(node->statements);
    if (node->init_value) node->init_value = optimize_node(node->init_value);
    if (node->update_expr) node->update_expr = optimize_node(node->update_expr);
    if (node->return_value) node->return_value = optimize_node(node->return_value);
    if (node->expr) node->expr = optimize_node(node->expr);
    if (node->args) node->args = optimize_ast_single_pass(node->args);
    if (node->left) node->left = optimize_node(node->left);
    if (node->right) node->right = optimize_node(node->right);
    if (node->callee) node->callee = optimize_node(node->callee);

    // Function Inlining a nivel AST y CTFE (Compile-Time Function Evaluation)
    if (node->type == AST_CALL_EXPR && node->callee && node->callee->name) {
        ASTNode* ctfe_res = try_ctfe_evaluate_call(node);
        if (ctfe_res != NULL) {
            folded_constants++;
            return ctfe_res;
        }

        ASTNode* inlined = try_inline_call_node(node);
        if (inlined != NULL) {
            folded_constants++;
            return optimize_node(inlined);
        }
    }

    // 1. Plegado de constantes en expresiones unarias
    if (node->type == AST_UNARY_EXPR && node->left) {
        if (node->left->type == AST_NUMBER || node->left->type == AST_BOOLEAN) {
            int val = node->left->int_value;
            if (node->op == '-') {
                folded_constants++;
                return make_number_node(-val, node->line);
            } else if (node->op == '!') {
                folded_constants++;
                return make_number_node(!val, node->line);
            } else if (node->op == '~') {
                folded_constants++;
                return make_number_node(~val, node->line);
            } else if (node->op == '+') {
                folded_constants++;
                return make_number_node(val, node->line);
            }
        } else if (node->left->type == AST_FLOAT_LITERAL) {
            if (node->op == '-') {
                folded_constants++;
                return make_float_node(-node->left->double_value, node->left->is_double, node->line);
            }
        }
    }

    // 2. Plegado de constantes en expresiones binarias
    if (node->type == AST_BINARY_EXPR && node->left && node->right) {
        // Constantes enteras o booleanas
        if ((node->left->type == AST_NUMBER || node->left->type == AST_BOOLEAN) &&
            (node->right->type == AST_NUMBER || node->right->type == AST_BOOLEAN)) {
            int a = node->left->int_value;
            int b = node->right->int_value;
            int res = 0;
            int valid = 1;

            if (node->op_str[0] != '\0') {
                if (strcmp(node->op_str, "==") == 0) res = (a == b);
                else if (strcmp(node->op_str, "!=") == 0) res = (a != b);
                else if (strcmp(node->op_str, "<=") == 0) res = (a <= b);
                else if (strcmp(node->op_str, ">=") == 0) res = (a >= b);
                else if (strcmp(node->op_str, "&&") == 0) res = (a && b);
                else if (strcmp(node->op_str, "||") == 0) res = (a || b);
                else if (strcmp(node->op_str, "<<") == 0) {
                    if (b >= 0 && b < 32) res = (a << b);
                    else valid = 0;
                }
                else if (strcmp(node->op_str, ">>") == 0) {
                    if (b >= 0 && b < 32) res = (a >> b);
                    else valid = 0;
                }
                else valid = 0;
            } else {
                switch (node->op) {
                    case '+': res = a + b; break;
                    case '-': res = a - b; break;
                    case '*': res = a * b; break;
                    case '/': 
                        if (b != 0) res = a / b;
                        else valid = 0;
                        break;
                    case '%': 
                        if (b != 0) res = a % b;
                        else valid = 0;
                        break;
                    case '<': res = (a < b); break;
                    case '>': res = (a > b); break;
                    case '&': res = (a & b); break;
                    case '|': res = (a | b); break;
                    case '^': res = (a ^ b); break;
                    default: valid = 0; break;
                }
            }

            if (valid) {
                folded_constants++;
                return make_number_node(res, node->line);
            }
        }

        // Constantes flotantes
        if (node->left->type == AST_FLOAT_LITERAL && node->right->type == AST_FLOAT_LITERAL) {
            double a = node->left->double_value;
            double b = node->right->double_value;
            int is_dbl = (node->left->is_double || node->right->is_double);
            double res = 0.0;
            int valid = 1;

            switch (node->op) {
                case '+': res = a + b; break;
                case '-': res = a - b; break;
                case '*': res = a * b; break;
                case '/': 
                    if (b != 0.0) res = a / b;
                    else valid = 0;
                    break;
                default: valid = 0; break;
            }

            if (valid) {
                folded_constants++;
                return make_float_node(res, is_dbl, node->line);
            }
        }

        // Simplificaciones algebraicas neutras
        // x + 0 = x
        if (node->op == '+' && node->right->type == AST_NUMBER && node->right->int_value == 0) {
            folded_constants++;
            return node->left;
        }
        // 0 + x = x
        if (node->op == '+' && node->left->type == AST_NUMBER && node->left->int_value == 0) {
            folded_constants++;
            return node->right;
        }
        // x - 0 = x
        if (node->op == '-' && node->right->type == AST_NUMBER && node->right->int_value == 0) {
            folded_constants++;
            return node->left;
        }
        // x * 1 = x
        if (node->op == '*' && node->right->type == AST_NUMBER && node->right->int_value == 1) {
            folded_constants++;
            return node->left;
        }
        // 1 * x = x
        if (node->op == '*' && node->left->type == AST_NUMBER && node->left->int_value == 1) {
            folded_constants++;
            return node->right;
        }
        // x * 0 = 0 (solo si la otra expresión no tiene efectos secundarios)
        if (node->op == '*' && node->right->type == AST_NUMBER && node->right->int_value == 0) {
            if (is_pure_expression(node->left)) {
                folded_constants++;
                return make_number_node(0, node->line);
            }
        }
        if (node->op == '*' && node->left->type == AST_NUMBER && node->left->int_value == 0) {
            if (is_pure_expression(node->right)) {
                folded_constants++;
                return make_number_node(0, node->line);
            }
        }
        // x / 1 = x
        if (node->op == '/' && node->right->type == AST_NUMBER && node->right->int_value == 1) {
            folded_constants++;
            return node->left;
        }
        // x % 1 = 0
        if (node->op == '%' && node->right->type == AST_NUMBER && node->right->int_value == 1) {
            if (is_pure_expression(node->left)) {
                folded_constants++;
                return make_number_node(0, node->line);
            }
        }
        // x - x = 0
        if (node->op == '-' && are_expressions_equivalent(node->left, node->right) && is_pure_expression(node->left)) {
            folded_constants++;
            return make_number_node(0, node->line);
        }
        // x / x = 1
        if (node->op == '/' && are_expressions_equivalent(node->left, node->right) && is_pure_expression(node->left)) {
            folded_constants++;
            return make_number_node(1, node->line);
        }
        // Comparaciones CSE entre expresiones equivalentes puras: x == x, x != x, etc.
        if (are_expressions_equivalent(node->left, node->right) && is_pure_expression(node->left)) {
            if (node->op_str[0] != '\0') {
                if (strcmp(node->op_str, "==") == 0 || strcmp(node->op_str, "<=") == 0 || strcmp(node->op_str, ">=") == 0) {
                    folded_constants++;
                    return make_number_node(1, node->line);
                }
                if (strcmp(node->op_str, "!=") == 0 || strcmp(node->op_str, "<") == 0 || strcmp(node->op_str, ">") == 0) {
                    folded_constants++;
                    return make_number_node(0, node->line);
                }
            } else if (node->op == '<' || node->op == '>') {
                folded_constants++;
                return make_number_node(0, node->line);
            }
        }
        // x ^ x = 0
        if (node->op == '^' && are_expressions_equivalent(node->left, node->right) && is_pure_expression(node->left)) {
            folded_constants++;
            return make_number_node(0, node->line);
        }
        // x & 0 = 0, x & x = x
        if (node->op == '&') {
            if (node->right->type == AST_NUMBER && node->right->int_value == 0) {
                if (is_pure_expression(node->left)) {
                    folded_constants++;
                    return make_number_node(0, node->line);
                }
            } else if (node->left->type == AST_NUMBER && node->left->int_value == 0) {
                if (is_pure_expression(node->right)) {
                    folded_constants++;
                    return make_number_node(0, node->line);
                }
            } else if (are_expressions_equivalent(node->left, node->right) && is_pure_expression(node->left)) {
                folded_constants++;
                return node->left;
            }
        }
        // x | 0 = x, 0 | x = x, x | x = x
        if (node->op == '|') {
            if (node->right->type == AST_NUMBER && node->right->int_value == 0) {
                folded_constants++;
                return node->left;
            } else if (node->left->type == AST_NUMBER && node->left->int_value == 0) {
                folded_constants++;
                return node->right;
            } else if (are_expressions_equivalent(node->left, node->right) && is_pure_expression(node->left)) {
                folded_constants++;
                return node->left;
            }
        }
        // x ^ 0 = x, 0 ^ x = x
        if (node->op == '^') {
            if (node->right->type == AST_NUMBER && node->right->int_value == 0) {
                folded_constants++;
                return node->left;
            } else if (node->left->type == AST_NUMBER && node->left->int_value == 0) {
                folded_constants++;
                return node->right;
            }
        }
        // Identidades algebraicas intra-expresion (a - a = 0, a ^ a = 0, a == a = 1, etc.)
        if (is_pure_expression(node->left) && are_expressions_equivalent(node->left, node->right)) {
            if (node->op == '-') {
                folded_constants++;
                return make_number_node(0, node->line);
            }
            if (node->op == '^') {
                folded_constants++;
                return make_number_node(0, node->line);
            }
            if (node->op_str[0] != '\0') {
                if (strcmp(node->op_str, "==") == 0 || strcmp(node->op_str, "<=") == 0 || strcmp(node->op_str, ">=") == 0) {
                    folded_constants++;
                    return make_number_node(1, node->line);
                }
                if (strcmp(node->op_str, "!=") == 0 || strcmp(node->op_str, "<") == 0 || strcmp(node->op_str, ">") == 0) {
                    folded_constants++;
                    return make_number_node(0, node->line);
                }
            }
        }
        // Identidades booleanas && y ||
        if (node->op_str[0] != '\0') {
            if (strcmp(node->op_str, "&&") == 0) {
                if ((node->left->type == AST_NUMBER || node->left->type == AST_BOOLEAN) && node->left->int_value == 0) {
                    folded_constants++;
                    return make_number_node(0, node->line);
                }
                if ((node->right->type == AST_NUMBER || node->right->type == AST_BOOLEAN) && node->right->int_value == 0) {
                    if (is_pure_expression(node->left)) {
                        folded_constants++;
                        return make_number_node(0, node->line);
                    }
                }
                if ((node->left->type == AST_NUMBER || node->left->type == AST_BOOLEAN) && node->left->int_value != 0) {
                    folded_constants++;
                    return node->right;
                }
                if ((node->right->type == AST_NUMBER || node->right->type == AST_BOOLEAN) && node->right->int_value != 0) {
                    folded_constants++;
                    return node->left;
                }
            } else if (strcmp(node->op_str, "||") == 0) {
                if ((node->left->type == AST_NUMBER || node->left->type == AST_BOOLEAN) && node->left->int_value != 0) {
                    folded_constants++;
                    return make_number_node(1, node->line);
                }
                if ((node->right->type == AST_NUMBER || node->right->type == AST_BOOLEAN) && node->right->int_value != 0) {
                    if (is_pure_expression(node->left)) {
                        folded_constants++;
                        return make_number_node(1, node->line);
                    }
                }
                if ((node->left->type == AST_NUMBER || node->left->type == AST_BOOLEAN) && node->left->int_value == 0) {
                    folded_constants++;
                    return node->right;
                }
                if ((node->right->type == AST_NUMBER || node->right->type == AST_BOOLEAN) && node->right->int_value == 0) {
                    folded_constants++;
                    return node->left;
                }
            }
        }

    }

    // 3. Eliminación de código muerto en if (condición constante)
    if (node->type == AST_IF && node->expr) {
        if (node->expr->type == AST_NUMBER || node->expr->type == AST_BOOLEAN) {
            dead_code_eliminations++;
            if (node->expr->int_value != 0) {
                // Siempre verdadero: conservamos el bloque body
                return node->body;
            } else {
                // Siempre falso: conservamos el else_branch si existe, o un bloque vacío
                if (node->else_branch) {
                    return node->else_branch;
                } else {
                    ASTNode* empty_block = create_ast_node(AST_BLOCK, node->line);
                    return empty_block;
                }
            }
        }
    }

    // 4. Eliminación de bucles while con condición siempre falsa
    if (node->type == AST_WHILE && node->expr) {
        if ((node->expr->type == AST_NUMBER || node->expr->type == AST_BOOLEAN) && node->expr->int_value == 0) {
            dead_code_eliminations++;
            ASTNode* empty_block = create_ast_node(AST_BLOCK, node->line);
            return empty_block;
        }
    }

    // 5. Desenroscado completo de bucles pequenos y Auto-Vectorización SIMD
    if (node->type == AST_FOR) {
        ASTNode* unrolled = try_unroll_for_loop(node);
        if (unrolled != NULL) {
            return optimize_node(unrolled);
        }
        ASTNode* vectorized = try_vectorize_for_loop(node);
        if (vectorized != NULL) {
            return optimize_node(vectorized);
        }
    }

    // 6. Eliminación de código inalcanzable tras return/break/continue y CSE a nivel de bloque
    if (node->type == AST_BLOCK) {
        if (node->statements != NULL) {
            ASTNode* curr_stmt = node->statements;
            while (curr_stmt != NULL) {
                if (curr_stmt->type == AST_RETURN_STATEMENT ||
                    curr_stmt->type == AST_BREAK ||
                    curr_stmt->type == AST_CONTINUE) {
                    if (curr_stmt->next != NULL) {
                        curr_stmt->next = NULL;
                        dead_code_eliminations++;
                    }
                    break;
                }
                curr_stmt = curr_stmt->next;
            }
        }
        apply_block_cse(node);
    }

    // 7. Izado de Código Invariante de Bucles (LICM - Loop-Invariant Code Motion)
    if ((node->type == AST_FOR || node->type == AST_WHILE) && node->body && node->body->type == AST_BLOCK) {
        const char* mut_list[64];
        int mut_count = 0;
        if (node->type == AST_FOR && node->init_value) {
            if (node->init_value->type == AST_VAR_DECLARATION && node->init_value->name) {
                mut_list[mut_count++] = node->init_value->name;
            }
        }
        if (node->update_expr) collect_mutated_vars(node->update_expr, mut_list, &mut_count, 64);
        collect_mutated_vars(node->body, mut_list, &mut_count, 64);

        ASTNode* prev_s = NULL;
        ASTNode* s = node->body->statements;
        while (s != NULL) {
            if (s->type == AST_VAR_DECLARATION && s->init_value != NULL && s->is_static == 0 && s->is_array == 0) {
                int is_var_mutated = 0;
                if (s->name != NULL) {
                    for (int mi = 0; mi < mut_count; mi++) {
                        if (strcmp(mut_list[mi], s->name) == 0) {
                            is_var_mutated = 1;
                            break;
                        }
                    }
                }
                if (!is_var_mutated &&
                    is_pure_expression(s->init_value) &&
                    (s->init_value->type == AST_BINARY_EXPR || s->init_value->type == AST_UNARY_EXPR || s->init_value->type == AST_NUMBER) &&
                    !expr_uses_any_var(s->init_value, mut_list, mut_count)) {
                    // Invariante detectado: izar fuera del bucle
                    if (prev_s == NULL) node->body->statements = s->next;
                    else prev_s->next = s->next;

                    ASTNode* hoisted = s;
                    hoisted->next = node;

                    ASTNode* wrapper = create_ast_node(AST_BLOCK, node->line);
                    wrapper->statements = hoisted;
                    folded_constants++;
                    return wrapper;
                }
            }
            prev_s = s;
            s = s->next;
        }
    }

    return node;
}

static ASTNode* optimize_ast_single_pass(ASTNode* root) {
    if (!root) return NULL;
    ASTNode* curr = root;
    ASTNode* prev = NULL;
    ASTNode* new_root = NULL;

    while (curr) {
        ASTNode* next = curr->next;
        ASTNode* opt = optimize_node(curr);
        if (opt) {
            opt->next = NULL;
            if (!new_root) {
                new_root = opt;
            } else if (prev) {
                prev->next = opt;
            }
            prev = opt;
        }
        curr = next;
    }
    return new_root;
}

ASTNode* optimize_ast(ASTNode* root) {
    if (!root) return NULL;
    while (opt_inline_funcs != NULL) {
        OptInlineFunc* tmp = opt_inline_funcs->next;
        free(opt_inline_funcs);
        opt_inline_funcs = tmp;
    }
    collect_opt_inline_candidates(root);
    run_escape_analysis(root);

    int max_passes = 4;
    ASTNode* curr = root;
    while (max_passes-- > 0) {
        int initial_folded = folded_constants;
        int initial_dead = dead_code_eliminations;
        int initial_unrolled = unrolled_loops;
        int initial_cse = cse_eliminations;
        int initial_escape = escape_promotions;
        curr = optimize_ast_single_pass(curr);
        run_escape_analysis(curr);
        if (folded_constants == initial_folded && dead_code_eliminations == initial_dead &&
            unrolled_loops == initial_unrolled && cse_eliminations == initial_cse &&
            escape_promotions == initial_escape) {
            break;
        }
    }

    while (opt_inline_funcs != NULL) {
        OptInlineFunc* tmp = opt_inline_funcs->next;
        free(opt_inline_funcs);
        opt_inline_funcs = tmp;
    }
    return curr;
}
