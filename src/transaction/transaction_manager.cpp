// Copyright (c) 2023-2027 Renmin University of China
// SPDX-License-Identifier: MulanPSL-2.0

#include "transaction_manager.h"
#include "system/sm_manager.h"
#include "transaction/concurrency/lock_manager.h"
#include "index/index_manager.h"

/**
 * @brief 创建新事务并由 *this 独占。
 * @note 不要从外部传入 Transaction*。所有事务都必须由本函数 make_unique 后放入 txn_map_。
 */
Transaction* TransactionManager::begin(LogManager* log_manager) {
    // Todo:
    // 1. 分配新的 txn_id，make_unique<Transaction>。
    // 2. 把 unique_ptr 移入 txn_map_。
    // 3. 返回表中的借用指针。

    std::lock_guard<std::mutex> lock(latch_); 
    
    txn_id_t txn_id = next_txn_id_++;
    
    auto txn = std::make_unique<Transaction>(txn_id);
    Transaction* raw_ptr = txn.get(); // 提取裸指针用于返回
    
    txn_map_[txn_id] = std::move(txn); // 移入 map 中
    
    return raw_ptr;
}

/**
 * @brief 事务的提交方法。
 */
void TransactionManager::commit(Transaction* txn, LogManager* log_manager) {
    // Todo:
    // 释放锁，清理写集，将事务从 txn_map_ 移除（unique_ptr 析构即释放对象）。
    
    // 1. 逐个释放该事务持有的所有锁
    auto& lock_set = txn->lock_set(); // 名字以实际头文件为准
    for (auto& lock_id : lock_set) {
        lock_manager_->unlock(txn, lock_id);
    }
    lock_set.clear();
    
    // 2. 清空写集合
    txn->write_set().clear();
    
    // 3. 设置状态
    txn->set_state(TransactionState::COMMITTED);
    
    // 4. 从事务表中移除
    std::lock_guard<std::mutex> lock(latch_);
    txn_map_.erase(txn->get_transaction_id());
}

/**
 * @brief 事务的终止（回滚）方法。
 */
void TransactionManager::abort(Transaction* txn, LogManager* log_manager) {
    // Todo:
    // 按 write_set() 中的值记录撤销写操作，释放锁，再从 txn_map_ 移除事务。

    // 1. 回滚写操作（用引用获取 deque）
    auto& write_set = txn->write_set();
    while (!write_set.empty()) {
        auto& write_record = write_set.back();
        
        std::string tab_name = write_record.table_name(); 
        auto fh = sm_manager_->fhs_.at(tab_name).get(); 
        Rid rid = write_record.rid();
        
            switch (write_record.write_type()) {
            case WType::INSERT_TUPLE: {
                try {
                    auto record = fh->get_record(rid, nullptr);
                    for (const auto& index : sm_manager_->db_.get_table(tab_name).indexes) {
                        std::string ix_name = sm_manager_->get_index_manager()->make_index_name(tab_name, index.cols);
                        auto it = sm_manager_->indexes_.find(ix_name);
                        if (it != sm_manager_->indexes_.end()) {
                            std::vector<char> key = index.make_key(record->data);
                            it->second->delete_entry(key.data(), rid, nullptr);
                        }
                    }
                    fh->delete_record(rid, nullptr);
                } catch (...) {
                    // 记录已经不存在了，说明 Insert 时内部已经清理过，直接跳过
                }
                break;
            }
            case WType::DELETE_TUPLE: {
                // 撤销删除：先插回记录，再把索引加回去
                fh->insert_record(rid, write_record.record().data);
                for (const auto& index : sm_manager_->db_.get_table(tab_name).indexes) {
                    std::string ix_name = sm_manager_->get_index_manager()->make_index_name(tab_name, index.cols);
                    auto it = sm_manager_->indexes_.find(ix_name);
                    if (it != sm_manager_->indexes_.end()) {
                        std::vector<char> key = index.make_key(write_record.record().data);
                        it->second->insert_entry(key.data(), rid, nullptr);
                    }
                }
                break;
            }
            case WType::UPDATE_TUPLE: {
                // 撤销更新：先查出当前被改后的记录，删掉它的索引；再恢复旧记录，插回旧索引
                auto current_record = fh->get_record(rid, nullptr);
                for (const auto& index : sm_manager_->db_.get_table(tab_name).indexes) {
                    std::string ix_name = sm_manager_->get_index_manager()->make_index_name(tab_name, index.cols);
                    auto it = sm_manager_->indexes_.find(ix_name);
                    if (it != sm_manager_->indexes_.end()) {
                        // 删新键
                        std::vector<char> new_key = index.make_key(current_record->data);
                        it->second->delete_entry(new_key.data(), rid, nullptr);
                        // 插旧键
                        std::vector<char> old_key = index.make_key(write_record.record().data);
                        it->second->insert_entry(old_key.data(), rid, nullptr);
                    }
                }
                // 恢复表里的旧数据
                fh->update_record(rid, write_record.record().data, nullptr);
                break;
            }
        }
        write_set.pop_back();
    }
    
    // 2. 逐个释放该事务持有的所有锁
    auto& lock_set = txn->lock_set(); 
    for (auto& lock_id : lock_set) {
        lock_manager_->unlock(txn, lock_id);
    }
    lock_set.clear();
    
    // 3. 设置状态
    txn->set_state(TransactionState::ABORTED);
    
    // 4. 从事务表中移除（自动销毁）
    std::lock_guard<std::mutex> lock(latch_);
    txn_map_.erase(txn->get_transaction_id());
}
