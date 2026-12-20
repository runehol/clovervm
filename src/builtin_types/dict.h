#ifndef CL_DICT_H
#define CL_DICT_H

#include "gc/write_barrier.h"
#include "memory/root.h"
#include "object_model/builtin_class_registry.h"
#include "object_model/object.h"
#include "object_model/typed_value.h"
#include "runtime/fatal.h"
#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

namespace cl
{
    class ModuleObject;
    class ClassObject;
    struct DictStorageLayoutAssertions;
    class List;
    class String;
    class ThreadState;
    class Tuple;
    struct TrustedDictBytecodeAccess;

    // Only the initialized entry prefix is traced. The raw bucket indices
    // follow the entire entry capacity and must move with the backing.
    class DictBacking : public HeapObject
    {
        friend class Dict;
        friend struct TrustedDictBytecodeAccess;
        class Entry
        {
        public:
            Entry(Value _key, Value _value, TValue<SMI> _hash)
                : key(_key), value(_value), hash(_hash)
            {
            }
            Value key;
            Value value;
            TValue<SMI> hash;
            bool valid() const { return !key.is_not_present(); }
            void invalidate()
            {
                key = Value::not_present();
                value = Value::None();
                hash = TValue<SMI>::from_smi(0);
            }
        };

        static_assert(sizeof(Entry) == 3 * sizeof(Value));
        static_assert(std::is_trivially_copyable_v<Entry>);
        static constexpr int32_t empty_bucket = -1;
        static constexpr uint32_t capacity_for(uint32_t count)
        {
            return count - count / 4;
        }

        Member<TValue<SMI>> entry_count;
        uint32_t entry_capacity;
        uint32_t bucket_count;
        alignas(Entry) std::byte storage[sizeof(Entry)];

        Entry *entries() { return reinterpret_cast<Entry *>(storage); }
        size_t buckets_offset() const
        {
            return CL_OFFSETOF(DictBacking, storage) +
                   sizeof(Entry) * entry_capacity;
        }
        int32_t *buckets(size_t offset)
        {
            assert(offset == buckets_offset());
            return reinterpret_cast<int32_t *>(
                reinterpret_cast<std::byte *>(this) + offset);
        }
        size_t size() const
        {
            return static_cast<size_t>(entry_count.extract());
        }
        void append(Value key, Value value, TValue<SMI> hash)
        {
            size_t idx = size();
            assert(idx < entry_capacity);
            std::construct_at(entries() + idx, key, value, hash);
            entry_count = TValue<SMI>::from_smi(idx + 1);
        }

    public:
        static constexpr NativeLayoutId native_layout =
            NativeLayoutId::DictBacking;
        explicit DictBacking(uint32_t count)
            : HeapObject(native_layout), entry_count(TValue<SMI>::from_smi(0)),
              entry_capacity(capacity_for(count)), bucket_count(count)
        {
            std::fill_n(buckets(buckets_offset()), count, empty_bucket);
        }
        static size_t allocation_size_for(uint32_t count)
        {
            static_assert(sizeof(size_t) == 8);
            if(unlikely(count < 4 || !std::has_single_bit(count)))
                fatal("Invalid dictionary bucket count");
            return CL_OFFSETOF(DictBacking, storage) +
                   sizeof(Entry) * capacity_for(count) +
                   sizeof(int32_t) * count;
        }
        static size_t object_size_in_bytes(const DictBacking *backing)
        {
            return allocation_size_for(backing->bucket_count);
        }
        CL_DECLARE_SCALED_SMI_VALUE_SPAN(DictBacking, entry_count, storage, 0,
                                         3);
        CL_DECLARE_CUSTOM_OBJECT_SIZE(DictBacking,
                                      DictBacking::object_size_in_bytes);
    };

    class Dict : public Object
    {
    private:
        friend struct DictStorageLayoutAssertions;
        friend struct TrustedDictBytecodeAccess;

        using Entry = DictBacking::Entry;

    public:
        static constexpr uint32_t kPredefinedInlineSlotCount = 0;

        static constexpr NativeLayoutId native_layout = NativeLayoutId::Dict;

        struct EntryView
        {
            Value key;
            Value value;
        };

        class Iterator
        {
        public:
            EntryView operator*() const;
            Iterator &operator++();
            bool operator==(const Iterator &other) const;
            bool operator!=(const Iterator &other) const;

        private:
            friend class Dict;

            Iterator(const Dict *dict, size_t idx);
            void skip_dead_entries();

            const Dict *dict;
            size_t idx;
        };

        struct ItemResult
        {
            Value value;
            bool found;
        };

        struct SetDefaultResult
        {
            Value value;
            bool was_present;
        };

        explicit Dict(ClassObject *cls, ThreadState *thread);

        Dict(ClassObject *cls, ThreadState *thread, const Dict &other);

        [[nodiscard]] Expected<Value> get_item(ThreadState *thread, Value key);
        [[nodiscard]] Expected<ItemResult>
        get_item_if_present(ThreadState *thread, Value key);
        [[nodiscard]] Expected<Value> get_item_or_default(ThreadState *thread,
                                                          Value key,
                                                          Value default_value);
        [[nodiscard]] Expected<void> set_item(ThreadState *thread, Value key,
                                              Value value);
        [[nodiscard]] Expected<void> del_item(ThreadState *thread, Value key);
        [[nodiscard]] Expected<bool> contains(ThreadState *thread, Value key);
        [[nodiscard]] Expected<Value> pop(ThreadState *thread, Value key);
        [[nodiscard]] Expected<ItemResult>
        pop_item_if_present(ThreadState *thread, Value key);
        [[nodiscard]] Expected<Value> setdefault(ThreadState *thread, Value key,
                                                 Value default_value);
        [[nodiscard]] Expected<SetDefaultResult>
        setdefault_with_presence(ThreadState *thread, Value key,
                                 Value default_value);

        // The caller keeps each borrowed cell rooted through hash and equality
        // callbacks.
        [[nodiscard]] static Expected<Value>
        get_item(ThreadState *thread, Borrowed<TValue<Dict>> self,
                 Borrowed<> key);
        [[nodiscard]] static Expected<ItemResult>
        get_item_if_present(ThreadState *thread, Borrowed<TValue<Dict>> self,
                            Borrowed<> key);
        [[nodiscard]] static Expected<Value>
        get_item_or_default(ThreadState *thread, Borrowed<TValue<Dict>> self,
                            Borrowed<> key, Borrowed<> default_value);
        [[nodiscard]] static Expected<void>
        set_item(ThreadState *thread, Borrowed<TValue<Dict>> self,
                 Borrowed<> key, Borrowed<> value);
        [[nodiscard]] static Expected<void>
        del_item(ThreadState *thread, Borrowed<TValue<Dict>> self,
                 Borrowed<> key);
        [[nodiscard]] static Expected<bool>
        contains(ThreadState *thread, Borrowed<TValue<Dict>> self,
                 Borrowed<> key);
        [[nodiscard]] static Expected<Value>
        pop(ThreadState *thread, Borrowed<TValue<Dict>> self, Borrowed<> key);
        [[nodiscard]] static Expected<ItemResult>
        pop_item_if_present(ThreadState *thread, Borrowed<TValue<Dict>> self,
                            Borrowed<> key);
        [[nodiscard]] static Expected<Value>
        setdefault(ThreadState *thread, Borrowed<TValue<Dict>> self,
                   Borrowed<> key, Borrowed<> default_value);
        [[nodiscard]] static Expected<SetDefaultResult>
        setdefault_with_presence(ThreadState *thread,
                                 Borrowed<TValue<Dict>> self, Borrowed<> key,
                                 Borrowed<> default_value);

        [[nodiscard]] Expected<Value> get_item_for_str(ThreadState *thread,
                                                       TValue<String> key);
        [[nodiscard]] Expected<void>
        set_item_for_str(ThreadState *thread, TValue<String> key, Value value);
        [[nodiscard]] Expected<void> del_item_for_str(ThreadState *thread,
                                                      TValue<String> key);
        [[nodiscard]] Expected<bool> contains_for_str(ThreadState *thread,
                                                      TValue<String> key);
        [[nodiscard]] Expected<Value> pop_for_str(ThreadState *thread,
                                                  TValue<String> key);
        [[nodiscard]] Expected<Value> setdefault_for_str(ThreadState *thread,
                                                         TValue<String> key,
                                                         Value default_value);

        size_t size() const { return n_valid_entries; }
        bool empty() const { return n_valid_entries == 0; }
        int64_t table_generation() const { return table_generation_.extract(); }

        Iterator begin() const;
        Iterator end() const;
        size_t entry_storage_size() const { return backing->size(); }
        bool entry_at(size_t idx, EntryView &out) const;

        void clear();
        [[nodiscard]] TValue<Dict> copy(ThreadState *thread) const;
        [[nodiscard]] Value keys();
        [[nodiscard]] Value values();
        [[nodiscard]] Value items();
        [[nodiscard]] Value popitem(ThreadState *thread);
        [[nodiscard]] Expected<void> update_from_dict(ThreadState *thread,
                                                      Dict *other);
        [[nodiscard]] static Expected<void>
        update_from_dict(ThreadState *thread, Borrowed<TValue<Dict>> self,
                         Borrowed<TValue<Dict>> source);
        [[nodiscard]] static Value from_tuple_keys(ThreadState *thread,
                                                   Tuple *keys, Value value);
        [[nodiscard]] static Value from_tuple_keys(ThreadState *thread,
                                                   Borrowed<TValue<Tuple>> keys,
                                                   Borrowed<> value);
        [[nodiscard]] static Value from_list_keys(ThreadState *thread,
                                                  List *keys, Value value);
        [[nodiscard]] static Value from_list_keys(ThreadState *thread,
                                                  Borrowed<TValue<List>> keys,
                                                  Borrowed<> value);

        // Raw string-keyed storage operations. These are only for VM-owned
        // dictionaries whose shape and contents are known string-keyed, or for
        // trusted handlers after exact receiver/key guards. Python-visible dict
        // operations must use the semantic APIs above.
        [[nodiscard]] Value string_keyed_lookup(ThreadState *thread,
                                                TValue<String> key) const;
        void string_keyed_insert(ThreadState *thread, TValue<String> key,
                                 Value value);
        // Report duplicates without replacing their key or value. Merge keeps
        // the inserted prefix and returns the conflicting source key.
        [[nodiscard]] bool string_keyed_insert_if_absent(ThreadState *thread,
                                                         TValue<String> key,
                                                         Value value);
        [[nodiscard]] Optional<TValue<String>>
        merge_string_keyed_unique(ThreadState *thread, const Dict *source);
        [[nodiscard]] Value string_keyed_delete(ThreadState *thread,
                                                TValue<String> key);
        bool string_keyed_contains(ThreadState *thread,
                                   TValue<String> key) const;

    private:
        constexpr static int32_t tombstone = -2;
        constexpr static int32_t not_present = DictBacking::empty_bucket;
        constexpr static uint32_t min_table_size = 16;

        NOINLINE void insert_hashed(ThreadState *thread, TValue<String> key,
                                    Value value, TValue<SMI> hash);
        NOINLINE void insert_colliding(ThreadState *thread, TValue<String> key,
                                       Value value, TValue<SMI> hash);

        NOINLINE void insert_absent(ThreadState *thread, TValue<String> key,
                                    Value value, TValue<SMI> hash,
                                    int32_t *bucket);

        const int32_t *find_entry(ThreadState *thread,
                                  TValue<String> key) const;
        const int32_t *
        find_entry_with_provided_hash(ThreadState *thread, TValue<String> key,
                                      TValue<SMI> hash_smi) const;
        int32_t *find_entry(ThreadState *thread, TValue<String> key);
        int32_t *find_entry_with_provided_hash(ThreadState *thread,
                                               TValue<String> key,
                                               TValue<SMI> hash_smi);

        struct Probe
        {
            TValue<SMI> hash;
            size_t hash_idx;
            int64_t first_tombstone_idx;
            TValue<SMI> table_generation;
        };

        Probe probe_start(TValue<SMI> hash) const
        {
            return Probe{hash,
                         static_cast<uint64_t>(hash.extract()) & hash_mask, -1,
                         table_generation_};
        }
        void probe_advance(Probe &probe) const
        {
            probe.hash_idx = (probe.hash_idx + 1) & hash_mask;
        }
        void probe_record_tombstone(Probe &probe, int32_t entry_status) const
        {
            assert(entry_status == tombstone);
            if(probe.first_tombstone_idx < 0)
            {
                probe.first_tombstone_idx =
                    static_cast<int64_t>(probe.hash_idx);
            }
        }
        void probe_clear_recorded_tombstone(Probe &probe) const
        {
            probe.first_tombstone_idx = -1;
        }
        bool probe_recorded_tombstone_still_available(const Probe &probe) const
        {
            return probe.first_tombstone_idx >= 0 &&
                   buckets()[static_cast<size_t>(probe.first_tombstone_idx)] ==
                       tombstone;
        }
        size_t probe_write_slot(const Probe &probe) const
        {
            if(probe_recorded_tombstone_still_available(probe))
            {
                return static_cast<size_t>(probe.first_tombstone_idx);
            }
            return probe.hash_idx;
        }
        void write_new_at_slot(ThreadState *thread, int32_t &bucket,
                               TValue<SMI> hash, Value key, Value value)
        {
            int32_t idx = static_cast<int32_t>(backing->size());
            ensure_write_barrier(thread, backing.extract());
            backing->append(key, value, hash);
            bucket = idx;
            ++n_valid_entries;
        }
        [[nodiscard]] bool try_write_existing(int32_t entry_idx, Value value)
        {
            assert(entry_idx >= 0 &&
                   static_cast<size_t>(entry_idx) < backing->size());
            Entry &entry = entries()[entry_idx];
            assert(entry.valid());
            if(needs_write_barrier(backing.extract(), value))
                return false;
            entry.value = value;
            return true;
        }
        NOINLINE void write_existing_slow(ThreadState *thread,
                                          int32_t entry_idx, Value value)
        {
            ensure_write_barrier(thread, backing.extract());
            entries()[entry_idx].value = value;
        }
        void write_existing(ThreadState *thread, int32_t entry_idx, Value value)
        {
            if(!try_write_existing(entry_idx, value))
                write_existing_slow(thread, entry_idx, value);
        }
        void copy_stored_entry(ThreadState *thread, Value key, Value value,
                               TValue<SMI> hash)
        {
            resize_general_if_needed(thread);
            uint64_t raw_hash = hash.extract();
            size_t hash_idx = raw_hash & hash_mask;
            int32_t *indices = buckets();
            while(indices[hash_idx] != not_present)
            {
                hash_idx = (hash_idx + 1) & hash_mask;
            }
            write_new_at_slot(thread, indices[hash_idx], hash, key, value);
        }
        void delete_entry_at_slot(ThreadState *thread, size_t hash_idx)
        {
            int32_t &bucket = buckets()[hash_idx];
            int32_t entry_idx = bucket;
            assert(entry_idx >= 0);
            entries()[entry_idx].invalidate();
            bucket = tombstone;
            --n_valid_entries;
        }
        void resize_general_if_needed(ThreadState *thread)
        {
            if(needs_resize_for_insert())
            {
                grow(thread);
            }
        }
        bool needs_resize_for_insert() const
        {
            return backing->size() == backing->entry_capacity;
        }
        bool entry_still_matches(TValue<SMI> generation, size_t hash_idx,
                                 int32_t entry_idx, Value candidate_key) const
        {
            if(table_generation_ != generation)
            {
                return false;
            }
            if(hash_idx >= backing->bucket_count ||
               buckets()[hash_idx] != entry_idx)
            {
                return false;
            }
            if(entry_idx < 0 ||
               static_cast<size_t>(entry_idx) >= backing->size())
            {
                return false;
            }
            const Entry &entry = entries()[entry_idx];
            return entry.valid() && entry.key == candidate_key;
        }

        [[nodiscard]] static Expected<size_t>
        find_entry_slot_for_general_insert(ThreadState *thread,
                                           Borrowed<TValue<Dict>> self,
                                           Borrowed<> borrowed_key,
                                           TValue<SMI> hash_smi);
        [[nodiscard]] static Expected<int32_t>
        find_entry_index_for_general_lookup(ThreadState *thread,
                                            Borrowed<TValue<Dict>> self,
                                            Borrowed<> borrowed_key,
                                            TValue<SMI> hash_smi);
        [[nodiscard]] static Expected<int64_t>
        find_entry_slot_for_general_lookup(ThreadState *thread,
                                           Borrowed<TValue<Dict>> self,
                                           Borrowed<> borrowed_key,
                                           TValue<SMI> hash_smi);

        [[nodiscard]] static Expected<void>
        insert_with_known_hash(ThreadState *thread, Borrowed<TValue<Dict>> self,
                               Borrowed<> key, Borrowed<> value,
                               TValue<SMI> hash);
        ItemResult string_keyed_get_if_present(ThreadState *thread,
                                               TValue<String> key) const;
        ItemResult string_keyed_pop_if_present(ThreadState *thread,
                                               TValue<String> key);
        SetDefaultResult string_keyed_setdefault(ThreadState *thread,
                                                 TValue<String> key,
                                                 Value default_value);
        void promote_to_general_shape(ThreadState *thread);
        void maybe_promote_to_general_shape(ThreadState *thread);
        void grow(ThreadState *thread);
        void increment_table_generation()
        {
            int64_t generation = table_generation_.extract();
            assert(generation < value_smi_max);
            table_generation_ = TValue<SMI>::from_smi(generation + 1);
        }

        Entry *entries() { return backing->entries(); }
        const Entry *entries() const { return backing->entries(); }
        int32_t *buckets() { return backing->buckets(buckets_offset); }
        const int32_t *buckets() const
        {
            return backing->buckets(buckets_offset);
        }

        MemberHeapPtr<DictBacking> backing;
        size_t buckets_offset;
        uint32_t hash_mask;
        uint32_t n_valid_entries;
        TValue<SMI> table_generation_;

    public:
        CL_DECLARE_STATIC_VALUE_SPAN_EXTENDS(Dict, Object, 1);
        CL_DECLARE_STATIC_OBJECT_SIZE(Dict);
    };

    struct TrustedDictBytecodeAccess
    {
        static constexpr int64_t ProbeMiss = -1;
        static constexpr int64_t ProbeContinue = -2;
        static constexpr int64_t InsertProbeEmpty = -3;
        static constexpr int64_t InsertProbeTombstone = -4;
        static constexpr int64_t InsertProbeHashMiss = -5;
        static constexpr int64_t PopStringHit = -6;
        static constexpr int64_t PopStringMiss = -7;
        static constexpr int64_t PopGeneral = -8;

        struct StringKeyedSetDefaultResult
        {
            bool handled;
            Value value;
        };

        struct StringKeyedPopResult
        {
            int64_t status;
            Value value;
        };

        static bool next_entry(const Dict *dict, size_t &index, Value &key,
                               Value &value, TValue<SMI> &hash)
        {
            while(index < dict->backing->size())
            {
                Dict::Entry entry = dict->entries()[index++];
                if(entry.valid())
                {
                    key = entry.key;
                    value = entry.value;
                    hash = entry.hash;
                    return true;
                }
            }
            return false;
        }
        static void promote_string_keyed(ThreadState *thread, Dict *dict)
        {
            assert(dict->get_shape() ==
                   thread->get_exact_dict_string_key_shape());
            dict->promote_to_general_shape(thread);
        }
        static StringKeyedSetDefaultResult
        try_string_keyed_setdefault(ThreadState *thread, Dict *dict, Value key,
                                    Value default_value);
        static StringKeyedPopResult try_string_keyed_pop(ThreadState *thread,
                                                         Dict *dict, Value key);
        static void probe_start(const Dict *dict, TValue<SMI> hash,
                                TValue<SMI> *generation, size_t *hash_idx)
        {
            Dict::Probe probe = dict->probe_start(hash);
            *generation = probe.table_generation;
            *hash_idx = probe.hash_idx;
        }
        static int64_t probe_for_lookup(const Dict *dict, TValue<SMI> hash,
                                        size_t hash_idx)
        {
            assert(hash_idx < dict->backing->bucket_count);
            int32_t entry_idx = dict->buckets()[hash_idx];
            if(entry_idx == Dict::not_present)
            {
                return ProbeMiss;
            }
            if(entry_idx == Dict::tombstone)
            {
                return ProbeContinue;
            }
            assert(entry_idx >= 0 &&
                   static_cast<size_t>(entry_idx) < dict->backing->size());
            return dict->entries()[entry_idx].hash == hash ? entry_idx
                                                           : ProbeContinue;
        }
        static int64_t probe_for_insert(const Dict *dict, TValue<SMI> hash,
                                        size_t hash_idx)
        {
            assert(hash_idx < dict->backing->bucket_count);
            int32_t entry_idx = dict->buckets()[hash_idx];
            if(entry_idx == Dict::not_present)
            {
                return InsertProbeEmpty;
            }
            if(entry_idx == Dict::tombstone)
            {
                return InsertProbeTombstone;
            }
            assert(entry_idx >= 0 &&
                   static_cast<size_t>(entry_idx) < dict->backing->size());
            return dict->entries()[entry_idx].hash == hash
                       ? entry_idx
                       : InsertProbeHashMiss;
        }
        static size_t probe_advance(const Dict *dict, size_t hash_idx)
        {
            return (hash_idx + 1) & dict->hash_mask;
        }
        static Value entry_key(const Dict *dict, int32_t entry_idx)
        {
            assert(entry_idx >= 0 &&
                   static_cast<size_t>(entry_idx) < dict->backing->size());
            assert(dict->entries()[entry_idx].valid());
            return dict->entries()[entry_idx].key;
        }
        static Value entry_value(const Dict *dict, int32_t entry_idx)
        {
            assert(entry_idx >= 0 &&
                   static_cast<size_t>(entry_idx) < dict->backing->size());
            assert(dict->entries()[entry_idx].valid());
            return dict->entries()[entry_idx].value;
        }
        static bool entry_still_matches(const Dict *dict,
                                        TValue<SMI> generation, size_t hash_idx,
                                        int32_t entry_idx, Value candidate_key)
        {
            return dict->entry_still_matches(generation, hash_idx, entry_idx,
                                             candidate_key);
        }
        static bool needs_resize_for_insert(const Dict *dict)
        {
            return dict->needs_resize_for_insert();
        }
        static void resize_for_insert(ThreadState *thread, Dict *dict)
        {
            dict->resize_general_if_needed(thread);
        }
        static void insert_new(ThreadState *thread, Dict *dict, size_t hash_idx,
                               int64_t first_tombstone_idx, TValue<SMI> hash,
                               Value key, Value value)
        {
            assert(hash_idx < dict->backing->bucket_count);
            int32_t *indices = dict->buckets();
            assert(indices[hash_idx] == Dict::not_present);
            size_t write_idx = hash_idx;
            if(first_tombstone_idx >= 0)
            {
                size_t tombstone_idx = static_cast<size_t>(first_tombstone_idx);
                if(tombstone_idx < dict->backing->bucket_count &&
                   indices[tombstone_idx] == Dict::tombstone)
                {
                    write_idx = tombstone_idx;
                }
            }
            dict->write_new_at_slot(thread, indices[write_idx], hash, key,
                                    value);
        }
        [[nodiscard]] static bool
        try_overwrite_entry(Dict *dict, int32_t entry_idx, Value value)
        {
            return dict->try_write_existing(entry_idx, value);
        }
        static void overwrite_entry_slow(ThreadState *thread, Dict *dict,
                                         int32_t entry_idx, Value value)
        {
            dict->write_existing_slow(thread, entry_idx, value);
        }
        static void delete_entry(ThreadState *thread, Dict *dict,
                                 size_t hash_idx)
        {
            assert(hash_idx < dict->backing->bucket_count);
            assert(dict->buckets()[hash_idx] >= 0);
            dict->delete_entry_at_slot(thread, hash_idx);
        }
    };

    class VirtualMachine;
    [[nodiscard]] Expected<TValue<Function>>
    make_dict_insert_if_absent_known_hash_function(VirtualMachine *vm);
    [[nodiscard]] Expected<TValue<Function>>
    make_call_keyword_error_function(VirtualMachine *vm);
    [[nodiscard]] Expected<TValue<Function>>
    make_call_keyword_merge_function(VirtualMachine *vm);
    [[nodiscard]] Expected<TValue<Function>>
    make_call_keyword_add_function(VirtualMachine *vm);
    [[nodiscard]] Value raise_call_keyword_mapping_error(ThreadState *thread,
                                                         Value callable,
                                                         Value source);
    [[nodiscard]] Value raise_duplicate_call_keyword(ThreadState *thread,
                                                     Value callable,
                                                     TValue<String> key);
    BuiltinClassDefinition make_dict_class(VirtualMachine *vm);
    void install_dict_class_methods(VirtualMachine *vm,
                                    ClassObject *type_error_class);
    void install_dict_python_methods(VirtualMachine *vm,
                                     ModuleObject *implementation_module);

};  // namespace cl

#endif  // CL_DICT_H
