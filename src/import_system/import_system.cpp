#include "import_system/import_system.h"

#include "builtin_types/dict.h"
#include "builtin_types/io_base.h"
#include "builtin_types/list.h"
#include "builtin_types/module_loader_object.h"
#include "builtin_types/module_object.h"
#include "builtin_types/module_spec_object.h"
#include "builtin_types/random_engine.h"
#include "builtin_types/str.h"
#include "builtin_types/text_codec.h"
#include "builtin_types/tuple.h"
#include "bytecode/code_object.h"
#include "compiler/codegen.h"
#include "compiler/parser.h"
#include "compiler/source_text.h"
#include "import_system/module_finder.h"
#include "import_system/native_extension_loader.h"
#include "memory/root.h"
#include "object_model/class_object.h"
#include "object_model/function.h"
#include "object_model/native_function.h"
#include "object_model/slot_dict.h"
#include "runtime/exception_object.h"
#include "runtime/exception_propagation.h"
#include "runtime/gc_module.h"
#include "runtime/runtime_helpers.h"
#include "runtime/thread_state.h"
#include "runtime/virtual_machine.h"
#include <vector>

namespace cl
{
    namespace
    {
        std::wstring string_to_wstring(TValue<String> string)
        {
            return string_as_wchar_t(string);
        }

        TValue<String> interned_string(ThreadState *thread,
                                       const std::wstring &text)
        {
            return thread->get_machine()->get_or_create_interned_string_value(
                text);
        }

        std::vector<std::wstring> split_module_name(const std::wstring &name)
        {
            std::vector<std::wstring> components;
            size_t start = 0;
            while(start <= name.size())
            {
                size_t dot = name.find(L'.', start);
                size_t end = dot == std::wstring::npos ? name.size() : dot;
                components.push_back(name.substr(start, end - start));
                if(dot == std::wstring::npos)
                {
                    break;
                }
                start = dot + 1;
            }
            return components;
        }

        std::wstring parent_module_name(const std::wstring &name)
        {
            size_t dot = name.rfind(L'.');
            if(dot == std::wstring::npos)
            {
                return std::wstring();
            }
            return name.substr(0, dot);
        }

        TValue<String> interned_string(ThreadState *thread, const wchar_t *text)
        {
            return thread->get_machine()->get_or_create_interned_string_value(
                text);
        }

        void set_module_attr(ThreadState *thread, ModuleObject *module,
                             const wchar_t *name, Value value)
        {
            bool stored = module->add_own_property(
                thread, interned_string(thread, name), value);
            assert(stored);
            (void)stored;
        }

        Expected<void> publish_module(ThreadState *thread,
                                      Borrowed<TValue<String>> name,
                                      Borrowed<TValue<ModuleObject>> module)
        {
            Borrowed<TValue<Dict>> modules =
                thread->get_machine()->imported_modules();
            return Dict::set_item(thread, modules, name.raw_borrow(),
                                  module.raw_borrow());
        }

        void remove_imported_module(ThreadState *thread,
                                    Borrowed<TValue<String>> name)
        {
            Borrowed<TValue<Dict>> modules =
                thread->get_machine()->imported_modules();
            CL_SWALLOW_EXCEPTION(
                thread, Dict::del_item(thread, modules, name.raw_borrow()));
        }

        Value set_module_not_found(ThreadState *thread,
                                   const std::wstring &module_name)
        {
            std::wstring message = L"No module named '";
            message += module_name;
            message += L"'";
            return thread->set_pending_builtin_exception_string(
                L"ModuleNotFoundError", string_value(thread, message));
        }

        Value get_cached_module(ThreadState *thread,
                                Borrowed<TValue<String>> name)
        {
            Borrowed<TValue<Dict>> modules =
                thread->get_machine()->imported_modules();
            Dict::ItemResult item = CL_TRY(
                Dict::get_item_if_present(thread, modules, name.raw_borrow()));
            if(!item.found)
                return Value::not_present();
            if(item.value.is_none())
                return set_module_not_found(thread,
                                            string_to_wstring(name.value()));
            return item.value;
        }

        Value set_not_a_package(ThreadState *thread,
                                const std::wstring &module_name,
                                const std::wstring &parent_name)
        {
            std::wstring message = L"No module named '";
            message += module_name;
            message += L"'; '";
            message += parent_name;
            message += L"' is not a package";
            return thread->set_pending_builtin_exception_string(
                L"ModuleNotFoundError", string_value(thread, message));
        }

        Value set_module_load_failed(ThreadState *thread,
                                     const std::wstring &module_name)
        {
            std::wstring message = L"cannot load module '";
            message += module_name;
            message += L"'";
            return thread->set_pending_builtin_exception_string(
                L"ImportError", string_value(thread, message));
        }

        Value set_cannot_import_name(ThreadState *thread, Value module,
                                     TValue<String> name)
        {
            std::wstring message = L"cannot import name '";
            message += string_to_wstring(name);
            message += L"' from '";
            if(has_native_layout<ModuleObject>(module))
            {
                Value module_name =
                    module.get_ptr<ModuleObject>()->get_name_binding();
                if(has_native_layout<String>(module_name))
                {
                    message += string_to_wstring(
                        TValue<String>::from_value_assumed(module_name));
                }
                else
                {
                    message += L"<unknown>";
                }
            }
            else
            {
                message += L"<unknown>";
            }
            message += L"'";
            return thread->set_pending_builtin_exception_string(
                L"ImportError", string_value(thread, message));
        }

        std::wstring module_name_for_message(Value module)
        {
            if(has_native_layout<ModuleObject>(module))
            {
                Value module_name =
                    module.get_ptr<ModuleObject>()->get_name_binding();
                if(has_native_layout<String>(module_name))
                {
                    return string_to_wstring(
                        TValue<String>::from_value_assumed(module_name));
                }
            }
            return L"<unknown>";
        }

        bool pending_exception_is_stop_iteration(ThreadState *thread)
        {
            switch(thread->pending_exception_kind())
            {
                case PendingExceptionKind::StopIteration:
                    return true;
                case PendingExceptionKind::Object:
                    return is_subclass_of(thread->pending_exception_object()
                                              .extract()
                                              ->get_shape()
                                              ->get_class(),
                                          thread->class_for_native_layout(
                                              NativeLayoutId::StopIteration));
                case PendingExceptionKind::None:
                    return false;
            }
            __builtin_unreachable();
        }

        Value set_bad_all_item(ThreadState *thread,
                               const std::wstring &module_name, Value item)
        {
            std::wstring message = L"Item in ";
            message += module_name;
            message += L".__all__ must be str, not ";
            message +=
                string_to_wstring(thread->class_of_value(item)->get_name());
            return thread->set_pending_builtin_exception_string(
                L"TypeError", string_value(thread, message));
        }

        bool string_starts_with_underscore(TValue<String> name)
        {
            String *str = name.extract();
            return str->count.extract() > 0 && str->data[0] == L'_';
        }

        void install_package_import_metadata(ThreadState *thread,
                                             ModuleObject *module,
                                             const ModuleSpec &spec)
        {
            if(spec.is_package)
            {
                StackRoot<TValue<List>> path(thread,
                                             thread->make_object_value<List>());
                for(const std::wstring &location:
                    spec.submodule_search_locations)
                {
                    path.extract()->append(
                        thread, interned_string(thread, location).raw_value());
                }
                set_module_attr(thread, module, L"__path__", path.raw_value());
            }
        }

        Value make_search_locations(ThreadState *thread, const ModuleSpec &spec)
        {
            if(!spec.is_package)
            {
                return Value::None();
            }

            StackRoot<TValue<List>> locations(
                thread, thread->make_object_value<List>());
            for(const std::wstring &location: spec.submodule_search_locations)
            {
                locations.extract()->append(
                    thread, interned_string(thread, location).raw_value());
            }
            return locations.raw_value();
        }

        std::wstring parent_name_for_spec(const ModuleSpec &spec)
        {
            return spec.is_package ? spec.name : parent_module_name(spec.name);
        }

        const wchar_t *loader_kind_for_spec(const ModuleSpec &spec)
        {
            switch(spec.kind)
            {
                case ModuleSpecKind::Source:
                    return L"source";
                case ModuleSpecKind::Builtin:
                    return L"builtin";
                case ModuleSpecKind::Namespace:
                    return L"namespace";
                case ModuleSpecKind::NativeExtension:
                    return L"native_extension";
            }
            __builtin_unreachable();
        }

        Value loader_path_for_spec(ThreadState *thread, const ModuleSpec &spec)
        {
            if(spec.kind == ModuleSpecKind::Source ||
               spec.kind == ModuleSpecKind::NativeExtension)
            {
                return interned_string(thread, spec.origin).raw_value();
            }
            return Value::None();
        }

        TValue<ModuleLoaderObject> make_module_loader(ThreadState *thread,
                                                      const ModuleSpec &spec)
        {
            Value name = spec.kind == ModuleSpecKind::Builtin
                             ? Value::None()
                             : interned_string(thread, spec.name).raw_value();
            return thread->make_object_value<ModuleLoaderObject>(
                interned_string(thread, loader_kind_for_spec(spec)).raw_value(),
                name, loader_path_for_spec(thread, spec));
        }

        TValue<ModuleSpecObject> make_module_spec_object(ThreadState *thread,
                                                         const ModuleSpec &spec,
                                                         Value loader,
                                                         Value search_locations)
        {
            return thread->make_object_value<ModuleSpecObject>(
                interned_string(thread, spec.name).raw_value(), loader,
                interned_string(thread, spec.origin).raw_value(),
                search_locations,
                spec.kind == ModuleSpecKind::Source ? Value::True()
                                                    : Value::False(),
                interned_string(thread, parent_name_for_spec(spec))
                    .raw_value());
        }

        TValue<ModuleObject> create_module_from_spec(ThreadState *thread,
                                                     const ModuleSpec &spec,
                                                     TValue<String> name)
        {
            const std::wstring package_name =
                spec.is_package ? spec.name : parent_module_name(spec.name);
            StackRoot<Value> search_locations(
                thread, make_search_locations(thread, spec));
            StackRoot<TValue<ModuleLoaderObject>> loader(
                thread, make_module_loader(thread, spec));
            StackRoot<TValue<ModuleSpecObject>> spec_object(
                thread,
                make_module_spec_object(thread, spec, loader.raw_value(),
                                        search_locations.value()));
            Value file = spec.kind == ModuleSpecKind::Namespace
                             ? Value::not_present()
                             : interned_string(thread, spec.origin).raw_value();
            StackRoot<TValue<ModuleObject>> module(
                thread,
                TValue<ModuleObject>::from_oop(thread->make_module_object(
                    name,
                    thread->get_machine()->global_builtins_module().raw_value(),
                    Value::None(),
                    interned_string(thread, package_name).raw_value(),
                    loader.raw_value(), spec_object.raw_value(), file)));
            install_package_import_metadata(thread, module.extract(), spec);
            return module.value();
        }

        Value load_builtin_module(ThreadState *thread, const ModuleSpec &spec,
                                  Borrowed<TValue<String>> name)
        {
            assert(spec.kind == ModuleSpecKind::Builtin);
            VirtualMachine *machine = thread->get_machine();
            if(spec.name == L"sys" || spec.name == L"builtins")
            {
                Borrowed<TValue<ModuleObject>> module =
                    spec.name == L"sys" ? machine->sys_module()
                                        : machine->global_builtins_module();
                CL_TRY(publish_module(thread, name, module));
                return module.raw_value();
            }
            else if(spec.name == L"gc")
            {
                StackRoot<TValue<ModuleObject>> module(
                    thread,
                    create_module_from_spec(thread, spec, name.value()));
                (void)module.extract()->delete_own_property(
                    thread, interned_string(thread, L"__file__"));
                CL_PROPAGATE_EXCEPTION(
                    install_gc_functions(thread, module.extract()));
                CL_TRY(publish_module(thread, name, module.borrow()));
                return module.raw_value();
            }
            else if(spec.name == L"_weakref")
            {
                StackRoot<TValue<ModuleObject>> module(
                    thread,
                    create_module_from_spec(thread, spec, name.value()));
                (void)module.extract()->delete_own_property(
                    thread, interned_string(thread, L"__file__"));
                for(const wchar_t *alias: {L"ref", L"ReferenceType"})
                {
                    CL_TRY(module.extract()->set_own_property(
                        thread,
                        machine->get_or_create_interned_string_value(alias),
                        Value::from_oop(thread->class_for_native_layout(
                            NativeLayoutId::WeakReference))));
                }
                CL_TRY(publish_module(thread, name, module.borrow()));
                return module.raw_value();
            }
            else if(spec.name == L"_random")
            {
                StackRoot<TValue<ModuleObject>> random(
                    thread,
                    create_module_from_spec(thread, spec, name.value()));
                (void)random.extract()->delete_own_property(
                    thread, interned_string(thread, L"__file__"));
                CL_PROPAGATE_EXCEPTION(
                    install_random_engine_functions(thread, random.extract()));
                CL_TRY(publish_module(thread, name, random.borrow()));
                return random.raw_value();
            }
            else if(spec.name == L"_io")
            {
                StackRoot<TValue<ModuleObject>> io(
                    thread,
                    create_module_from_spec(thread, spec, name.value()));
                // Builtins have an origin, but no filesystem __file__.
                (void)io.extract()->delete_own_property(
                    thread, interned_string(thread, L"__file__"));
                for(auto entry:
                    {std::pair{L"IOBase", NativeLayoutId::IOBase},
                     std::pair{L"RawIOBase", NativeLayoutId::RawIOBase},
                     std::pair{L"BufferedIOBase",
                               NativeLayoutId::BufferedIOBase}})
                {
                    CL_TRY(io.extract()->set_own_property(
                        thread,
                        machine->get_or_create_interned_string_value(
                            entry.first),
                        Value::from_oop(
                            thread->class_for_native_layout(entry.second))));
                }
                CL_TRY(io.extract()->set_own_property(
                    thread,
                    machine->get_or_create_interned_string_value(
                        L"BufferedReader"),
                    machine->buffered_reader_class().raw_value()));
                CL_TRY(io.extract()->set_own_property(
                    thread,
                    machine->get_or_create_interned_string_value(
                        L"BufferedWriter"),
                    machine->buffered_writer_class().raw_value()));
                CL_TRY(io.extract()->set_own_property(
                    thread,
                    machine->get_or_create_interned_string_value(
                        L"DEFAULT_BUFFER_SIZE"),
                    Value::from_smi(default_io_buffer_size())));
                CL_TRY(io.extract()->set_own_property(
                    thread,
                    machine->get_or_create_interned_string_value(L"FileIO"),
                    Value::from_oop(thread->class_for_native_layout(
                        NativeLayoutId::FileIO))));
                CL_TRY(io.extract()->set_own_property(
                    thread,
                    machine->get_or_create_interned_string_value(
                        L"UnsupportedOperation"),
                    Value::from_oop(thread->class_for_builtin_name(
                        L"UnsupportedOperation"))));
                auto decode = builtin_intrinsic_method(
                    L"_decode_utf8_stream_chunk", decode_utf8_stream_chunk);
                StackRoot<TValue<Function>> decode_function(
                    thread, CL_TRY(make_intrinsic_function(
                                machine, decode,
                                NativeFunctionMetadata::for_builtin_module(
                                    *io.extract()))));
                CL_TRY(io.extract()->set_own_property(
                    thread, interned_string(thread, decode.name),
                    decode_function.raw_value()));
                CL_TRY(publish_module(thread, name, io.borrow()));
                return io.raw_value();
            }
            else
            {
                return set_module_not_found(thread, spec.name);
            }
        }

        Value module_from_sys_modules_after_exec(ThreadState *thread,
                                                 Borrowed<TValue<String>> name)
        {
            Value module = get_cached_module(thread, name);
            if(module.is_not_present())
            {
                return thread->set_pending_builtin_exception_string(
                    L"ImportError",
                    L"loader removed module from sys.modules during import");
            }
            return module;
        }

        Value exec_source_module(ThreadState *thread, const ModuleSpec &spec,
                                 Borrowed<TValue<String>> name,
                                 ModuleObject *module,
                                 const wchar_t *embedded_source)
        {
            bool remove_module_on_exit = true;
            struct RemoveImportedModuleOnExit
            {
                ThreadState *thread;
                Borrowed<TValue<String>> name;
                bool *enabled;

                ~RemoveImportedModuleOnExit()
                {
                    if(*enabled)
                    {
                        remove_imported_module(thread, name);
                    }
                }
            } remove_imported_module_on_exit{thread, name,
                                             &remove_module_on_exit};

            std::optional<std::wstring> file_source;
            const wchar_t *source = embedded_source;
            if(source == nullptr)
            {
                file_source = read_source_text_file(spec.origin);
                if(!file_source.has_value())
                    return set_module_load_failed(thread, spec.name);
                source = file_source->c_str();
            }

            LanguageMode language_mode =
                spec.trusted_clover_extensions
                    ? LanguageMode::TrustedCloverExtensions
                    : LanguageMode::StandardsCompliant;
            Expected<CodeObject *> code = thread->compile_in_module(
                source, StartRule::File, module, language_mode);
            if(code.has_exception())
            {
                return Value::exception_marker();
            }
            Value result = thread->run_clovervm_code_object(code.value());
            if(result.is_exception_marker())
            {
                return result;
            }

            remove_module_on_exit = false;

            return module_from_sys_modules_after_exec(thread, name);
        }

        Value load_source_module(ThreadState *thread, const ModuleSpec &spec,
                                 Borrowed<TValue<String>> name,
                                 const wchar_t *embedded_source = nullptr)
        {
            StackRoot<TValue<ModuleObject>> module(
                thread, create_module_from_spec(thread, spec, name.value()));
            CL_TRY(publish_module(thread, name, module.borrow()));
            return exec_source_module(thread, spec, name, module.extract(),
                                      embedded_source);
        }

        Value load_namespace_module(ThreadState *thread, const ModuleSpec &spec,
                                    Borrowed<TValue<String>> name)
        {
            StackRoot<TValue<ModuleObject>> module(
                thread, create_module_from_spec(thread, spec, name.value()));
            CL_TRY(publish_module(thread, name, module.borrow()));
            return module.raw_value();
        }

        Value load_native_extension_module(ThreadState *thread,
                                           const ModuleSpec &spec,
                                           Borrowed<TValue<String>> name)
        {
            StackRoot<TValue<ModuleObject>> module(
                thread, create_module_from_spec(thread, spec, name.value()));
            CL_TRY(publish_module(thread, name, module.borrow()));

            Value result =
                exec_native_extension_module(thread, spec, module.extract());
            if(result.is_exception_marker())
            {
                remove_imported_module(thread, name);
                return Value::exception_marker();
            }
            return module_from_sys_modules_after_exec(thread, name);
        }

        Value load_from_spec(ThreadState *thread, const ModuleSpec &spec,
                             Borrowed<TValue<String>> name)
        {
            switch(spec.kind)
            {
                case ModuleSpecKind::Builtin:
                    return load_builtin_module(thread, spec, name);
                case ModuleSpecKind::Source:
                    return load_source_module(thread, spec, name);
                case ModuleSpecKind::Namespace:
                    return load_namespace_module(thread, spec, name);
                case ModuleSpecKind::NativeExtension:
                    return load_native_extension_module(thread, spec, name);
            }
            __builtin_unreachable();
        }

        Value import_hook_from_module_builtins(ThreadState *thread,
                                               ModuleObject *module)
        {
            Value builtins = module->get_builtins_binding();
            if(builtins.is_not_present())
            {
                builtins =
                    thread->get_machine()->global_builtins_module().raw_value();
            }
            if(!has_native_layout<ModuleObject>(builtins))
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError", L"__builtins__ must be a module");
            }

            TValue<String> import_name = interned_string(thread, L"__import__");
            Value hook =
                builtins.get_ptr<ModuleObject>()->get_own_property(import_name);
            if(hook.is_not_present())
            {
                return thread->set_pending_builtin_exception_string(
                    L"ImportError", L"__import__ not found");
            }
            return hook;
        }

        Value package_path(ThreadState *thread, Value parent,
                           const std::wstring &full_name,
                           const std::wstring &parent_name)
        {
            if(!has_native_layout<ModuleObject>(parent))
            {
                return set_not_a_package(thread, full_name, parent_name);
            }

            TValue<String> path_name = interned_string(thread, L"__path__");
            Value path =
                parent.get_ptr<ModuleObject>()->get_own_property(path_name);
            if(!has_native_layout<List>(path))
            {
                return set_not_a_package(thread, full_name, parent_name);
            }
            return path;
        }

        Value load_module_from_path(ThreadState *thread,
                                    const std::wstring &full_name,
                                    const std::wstring &leaf_name, List *path)
        {
            StackRoot<TValue<String>> name(thread,
                                           interned_string(thread, full_name));
            StackHeapRoot<List> search_path(thread, path);
            Value cached = get_cached_module(thread, name.borrow());
            if(!cached.is_not_present())
            {
                return cached;
            }

            std::optional<ModuleSpec> spec = find_module_spec(
                thread, full_name, leaf_name, search_path.get());
            if(!spec.has_value())
            {
                return Value::not_present();
            }

            return load_from_spec(thread, *spec, name.borrow());
        }

        Value load_package_child(ThreadState *thread,
                                 Borrowed<TValue<ModuleObject>> parent,
                                 Borrowed<TValue<String>> name)
        {
            ModuleObject *package = parent.extract();
            Value imported = package->get_own_property(name.value());
            if(!imported.is_not_present())
            {
                return imported;
            }

            Value package_path =
                package->get_own_property(interned_string(thread, L"__path__"));
            Value package_name = package->get_name_binding();
            if(!has_native_layout<List>(package_path) ||
               !has_native_layout<String>(package_name))
            {
                return Value::not_present();
            }

            std::wstring child_name = string_to_wstring(
                TValue<String>::from_value_assumed(package_name));
            child_name += L".";
            std::wstring leaf_name = string_to_wstring(name.value());
            child_name += leaf_name;
            StackRoot<Value> child(
                thread, load_module_from_path(thread, child_name, leaf_name,
                                              package_path.get_ptr<List>()));
            if(child.value().is_exception_marker() ||
               child.value().is_not_present())
            {
                return child.value();
            }

            bool stored = CL_TRY(parent.extract()->set_own_property(
                thread, name.value(), child.value()));
            assert(stored);
            (void)stored;
            return child.value();
        }

        Value set_missing_star_export(ThreadState *thread, Value module,
                                      TValue<String> name)
        {
            std::wstring message = L"module '";
            message += module_name_for_message(module);
            message += L"' has no attribute '";
            message += string_to_wstring(name);
            message += L"'";
            return thread->set_pending_builtin_exception_string(
                L"AttributeError", string_value(thread, message));
        }
    }  // namespace

    Value load_bootstrap_textio(ThreadState *thread, const wchar_t *source)
    {
        const ModuleSpec spec{
            .kind = ModuleSpecKind::Source,
            .name = L"_textio",
            .origin = L"<bootstrap _textio>",
            .trusted_clover_extensions = true,
            .submodule_search_locations = {},
        };
        StackRoot<TValue<String>> name(thread,
                                       interned_string(thread, spec.name));
        return load_source_module(thread, spec, name.borrow(), source);
    }

    Value import_module_absolute(ThreadState *thread, TValue<String> name)
    {
        std::wstring module_name = string_to_wstring(name);
        if(module_name.empty())
        {
            return set_module_not_found(thread, module_name);
        }
        std::vector<std::wstring> components = split_module_name(module_name);
        for(const std::wstring &component: components)
        {
            if(component.empty())
            {
                return set_module_not_found(thread, module_name);
            }
        }

        List *top_path = sys_path(thread);
        std::wstring current_name = components[0];
        StackRoot<Value> current(
            thread, load_module_from_path(thread, current_name, components[0],
                                          top_path));
        if(current.value().is_not_present())
        {
            return set_module_not_found(thread, current_name);
        }
        if(current.value().is_exception_marker())
        {
            return current.value();
        }

        for(size_t component_idx = 1; component_idx < components.size();
            ++component_idx)
        {
            std::wstring parent_name = current_name;
            current_name += L".";
            current_name += components[component_idx];
            Value path = package_path(thread, current.value(), current_name,
                                      parent_name);
            if(path.is_exception_marker())
            {
                return path;
            }

            StackRoot<Value> child(
                thread, load_module_from_path(thread, current_name,
                                              components[component_idx],
                                              path.get_ptr<List>()));
            if(child.value().is_not_present())
            {
                return set_module_not_found(thread, current_name);
            }
            if(child.value().is_exception_marker())
            {
                return child.value();
            }

            bool stored = CL_TRY(
                current.value().get_ptr<ModuleObject>()->set_own_property(
                    thread, interned_string(thread, components[component_idx]),
                    child.value()));
            assert(stored);
            (void)stored;
            current = child.value();
        }

        return current.value();
    }

    Value import_name_from_code(ThreadState *thread, CodeObject *code_object,
                                TValue<String> name, Value fromlist,
                                int64_t level)
    {
        ModuleObject *module = code_object->get_defining_module().extract();
        StackRoot<Value> import_hook(
            thread, import_hook_from_module_builtins(thread, module));
        if(import_hook.value().is_exception_marker())
        {
            return import_hook.value();
        }
        if(!has_native_layout<Function>(import_hook.value()))
        {
            return thread->set_pending_builtin_exception_string(
                L"TypeError", L"object is not callable");
        }

        StackRoot<Value> globals(
            thread, thread->make_object_value<SlotDict>(module).raw_value());
        StackRoot<Value> locals(thread, globals.value());
        StackRoot<Value> owned_fromlist(thread, fromlist);
        Value result = thread->call_clovervm_function(
            TValue<Function>::from_value_assumed(import_hook.value()),
            name.raw_value(), globals.value(), locals.value(),
            owned_fromlist.value(), Value::from_smi(level));
        return result;
    }

    Value import_from(ThreadState *thread, Value module, TValue<String> name)
    {
        if(!has_native_layout<ModuleObject>(module))
        {
            return set_cannot_import_name(thread, module, name);
        }
        StackRoot<TValue<ModuleObject>> parent(
            thread, TValue<ModuleObject>::from_value_assumed(module));
        StackRoot<TValue<String>> child_name(thread, name);
        Value imported =
            load_package_child(thread, parent.borrow(), child_name.borrow());
        if(imported.is_not_present())
        {
            return set_cannot_import_name(thread, parent.raw_value(),
                                          child_name.value());
        }
        return imported;
    }

    Value import_star(ThreadState *thread, CodeObject *code_object,
                      Value module)
    {
        if(!has_native_layout<ModuleObject>(module))
        {
            return thread->set_pending_builtin_exception_string(
                L"ImportError",
                L"from-import-* object has no __dict__ and no __all__");
        }

        StackRoot<TValue<ModuleObject>> source(
            thread, TValue<ModuleObject>::from_value_assumed(module));
        StackRoot<TValue<ModuleObject>> target(
            thread, code_object->get_defining_module());
        StackRoot<TValue<List>> names(thread,
                                      thread->make_object_value<List>());
        TValue<String> dunder_all = interned_string(thread, L"__all__");
        Value all = source.extract()->get_own_property(dunder_all);
        if(!all.is_not_present())
        {
            StackRoot<Value> iterator(
                thread, thread->call_clovervm_method(
                            all, thread->dunder_name(DunderName::Iter)));
            if(iterator.value().is_exception_marker())
            {
                return iterator.value();
            }

            const std::wstring module_name =
                module_name_for_message(source.raw_value());
            while(true)
            {
                StackRoot<Value> item(
                    thread, thread->call_clovervm_method(
                                iterator.value(),
                                thread->dunder_name(DunderName::Next)));
                if(item.value().is_exception_marker())
                {
                    if(pending_exception_is_stop_iteration(thread))
                    {
                        thread->clear_pending_exception();
                        break;
                    }
                    return item.value();
                }
                if(!has_native_layout<String>(item.value()))
                {
                    return set_bad_all_item(thread, module_name, item.value());
                }
                names.extract()->append(thread, item.value());
            }

            for(size_t i = 0; i < names.extract()->size(); ++i)
            {
                StackRoot<TValue<String>> name(
                    thread, TValue<String>::from_value_assumed(
                                names.extract()->item_unchecked(i)));
                StackRoot<Value> imported(
                    thread,
                    load_package_child(thread, source.borrow(), name.borrow()));
                if(imported.value().is_not_present())
                {
                    return set_missing_star_export(thread, source.raw_value(),
                                                   name.value());
                }
                if(imported.value().is_exception_marker())
                {
                    return imported.value();
                }
                if(!CL_TRY(target.extract()->set_own_property(
                       thread, name.value(), imported.value())))
                {
                    return thread->set_pending_builtin_exception_string(
                        L"TypeError",
                        L"module globals do not allow star import binding");
                }
            }
            return Value::None();
        }

        StackRoot<TValue<SlotDict>> source_dict(
            thread, thread->make_object_value<SlotDict>(source.extract()));
        for(SlotDict::EntryView entry: *source_dict.extract())
        {
            assert(has_native_layout<String>(entry.key));
            TValue<String> name = TValue<String>::from_value_assumed(entry.key);
            if(!string_starts_with_underscore(name))
            {
                names.extract()->append(thread, name.raw_value());
            }
        }

        for(size_t i = 0; i < names.extract()->size(); ++i)
        {
            TValue<String> name = TValue<String>::from_value_assumed(
                names.extract()->item_unchecked(i));
            Value value = source.extract()->get_own_property(name);
            if(value.is_not_present())
            {
                continue;
            }
            if(!CL_TRY(target.extract()->set_own_property(thread, name, value)))
            {
                return thread->set_pending_builtin_exception_string(
                    L"TypeError",
                    L"module globals do not allow star import binding");
            }
        }
        return Value::None();
    }

}  // namespace cl
