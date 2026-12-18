#ifndef CL_INTERN_STORE_H
#define CL_INTERN_STORE_H

#include <absl/container/flat_hash_map.h>

namespace cl
{

    template <typename BasicType, typename CLType> class InternStore
    {
    public:
        template <typename Source> CLType *find_raw(const Source &src) const
        {
            auto it = map.find(src);
            return it == map.end() ? nullptr : it->second;
        }

        template <typename Source, typename Factory>
        CLType *get_or_create_raw_with_factory(const Source &src,
                                               Factory &&factory)
        {
            auto it = map.find(src);
            if(it != map.end())
            {
                return it->second;
            }

            CLType *value = factory(src);
            map.emplace(BasicType(src), value);
            return value;
        }

        template <typename Visitor> void for_each_raw(Visitor &&visitor)
        {
            for(auto &entry: map)
            {
                visitor(entry.second);
            }
        }

    private:
        absl::flat_hash_map<BasicType, CLType *> map;
    };

}  // namespace cl

#endif  // CL_INTERN_STORE_H
