// Copyright (c) 2023-2027 Renmin University of China
// SPDX-License-Identifier: MulanPSL-2.0

#pragma once

#include <cstddef>
#include <memory>
#include <utility>
#include <vector>

#include "common/common.h"
#include "common/defs.h"
#include "common/errors.h"
#include "executor_abstract.h"
#include "record/rm_defs.h"
#include "system/sm_meta.h"

class NestedLoopJoinExecutor : public AbstractExecutor {
private:
    std::unique_ptr<AbstractExecutor> left_;   // 左儿子节点（需要join的表）
    std::unique_ptr<AbstractExecutor> right_;  // 右儿子节点（需要join的表）
    size_t len_;                               // join后获得的每条记录的长度
    std::vector<ColMeta> cols_;                // join后获得的记录的字段

    std::vector<Condition> fed_conds_;  // join条件
    bool is_end_ = false;                          // 标记是否已经扫描完
    std::unique_ptr<RmRecord> left_rec_ = nullptr; // 缓存当前左表的记录

public:
    NestedLoopJoinExecutor(std::unique_ptr<AbstractExecutor> left,
                           std::unique_ptr<AbstractExecutor> right,
                           std::vector<Condition> conds) {
        left_ = std::move(left);
        right_ = std::move(right);
        len_ = left_->tuple_len() + right_->tuple_len();
        cols_ = left_->cols();
        auto right_cols = right_->cols();
        for (auto& col : right_cols) {
            col.offset += static_cast<int>(left_->tuple_len());
        }

        cols_.insert(cols_.end(), right_cols.begin(), right_cols.end());
        is_end_ = false;
        fed_conds_ = std::move(conds);
    }

    // 1. 返回列信息（解决 AbstractExecutor::cols 报错）
    const std::vector<ColMeta>& cols() const override { return cols_; }
    size_t tuple_len() const override { return len_; }
    bool is_end() const override { return is_end_; } 

    // 2. 初始化
    void begin_tuple() override {
        is_end_ = false;
        left_->begin_tuple();
        right_->begin_tuple();
        if (left_->is_end() || right_->is_end()) {
            is_end_ = true;
            return;
        }
        left_rec_ = left_->next();
    }

    // 3. 推进游标
    void next_tuple() override {
        if (is_end_) return;
        right_->next_tuple();
        if (right_->is_end()) {
            left_->next_tuple();
            if (left_->is_end()) {
                is_end_ = true;
                return;
            }
            left_rec_ = left_->next();
            right_->begin_tuple();
        }
    }

    // 4. 返回拼接结果
    std::unique_ptr<RmRecord> next() override {
        if (is_end_ || right_->is_end()) return nullptr;
        auto right_rec = right_->next();
        if (!right_rec) return nullptr;
        
        auto result = std::make_unique<RmRecord>(len_);
        memcpy(result->data, left_rec_->data, left_->tuple_len());
        memcpy(result->data + left_->tuple_len(), right_rec->data, right_->tuple_len());
        return result;
    }

    Rid& rid() override { return abstract_rid_; }
};
