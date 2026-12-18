#include "scanner_coverage.h"
#include "clover_types.h"

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/RecordLayout.h>
#include <clang/Tooling/Tooling.h>
#include <llvm/Support/raw_ostream.h>

#include <cassert>
#include <cstdint>
#include <memory>
#include <string>

namespace cloverlint
{
    namespace
    {
        using namespace clang;

        constexpr uint64_t bits_per_word = 64;
        constexpr uint64_t bytes_per_word = 8;

        template <typename Decl>
        const Decl *find_decl(const DeclContext &scope, llvm::StringRef name)
        {
            auto &ctx = scope.getParentASTContext();
            for(const auto *decl: scope.lookup(&ctx.Idents.get(name)))
                if(const auto *result = llvm::dyn_cast<Decl>(decl))
                    return result;
            return nullptr;
        }

        const APValue &field_value(const APValue &value, QualType type,
                                   llvm::StringRef name)
        {
            const auto *record = type->getAsRecordDecl()->getDefinition();
            const auto *field = find_decl<FieldDecl>(*record, name);
            assert(field && "native layout descriptor field is missing");
            return value.getStructField(field->getFieldIndex());
        }

        bool needs_strong_slot(QualType type)
        {
            const auto *wrapper =
                llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(
                    type->getAsCXXRecordDecl());
            if(!wrapper)
                return false;
            auto name =
                wrapper->getSpecializedTemplate()->getQualifiedNameAsString();
            if(name == "cl::MemberHeapPtr")
                return true;
            if(name != "cl::Member")
                return false;
            auto payload = wrapper->getTemplateArgs()[0].getAsType();
            if(const auto *optional =
                   llvm::dyn_cast_or_null<ClassTemplateSpecializationDecl>(
                       payload->getAsCXXRecordDecl());
               optional &&
               optional->getSpecializedTemplate()->getQualifiedNameAsString() ==
                   "cl::Optional")
                payload = optional->getTemplateArgs()[0].getAsType();
            return classify(payload) == ReferenceKind::Snapshot;
        }

        struct StaticSpan
        {
            uint64_t offset_words;
            uint64_t count_words;

            bool covers(uint64_t field_offset_bits,
                        uint64_t field_size_bits) const
            {
                const uint64_t word = field_offset_bits / bits_per_word;
                return field_size_bits == bits_per_word &&
                       field_offset_bits % bits_per_word == 0 &&
                       word >= offset_words &&
                       word - offset_words < count_words;
            }
        };

        void check_fields(const CXXRecordDecl &object,
                          const CXXRecordDecl &record,
                          uint64_t base_offset_bits, StaticSpan span)
        {
            auto &ctx = record.getASTContext();
            const auto &layout = ctx.getASTRecordLayout(&record);
            for(const FieldDecl *field: record.fields())
            {
                if(!needs_strong_slot(field->getType()))
                    continue;
                const uint64_t offset =
                    base_offset_bits +
                    layout.getFieldOffset(field->getFieldIndex());
                if(span.covers(offset, ctx.getTypeSize(field->getType())))
                    continue;
                auto &diag = ctx.getDiagnostics();
                diag.Report(
                    field->getLocation(),
                    diag.getCustomDiagID(
                        DiagnosticsEngine::Warning,
                        "strong field %0 at byte %1 has no full aligned "
                        "cell in the GC scan span of %2"))
                    << field->getQualifiedNameAsString()
                    << std::to_string(offset / ctx.getCharWidth())
                    << object.getQualifiedNameAsString();
                diag.Report(
                    object.getLocation(),
                    diag.getCustomDiagID(DiagnosticsEngine::Note,
                                         "registered GC span is [%0, %1) "
                                         "bytes"))
                    << std::to_string(span.offset_words * bytes_per_word)
                    << std::to_string((span.offset_words + span.count_words) *
                                      bytes_per_word);
            }
            for(const auto &base: record.bases())
            {
                if(base.isVirtual())
                    continue;
                const auto *base_record =
                    base.getType()->getAsCXXRecordDecl()->getDefinition();
                check_fields(
                    object, *base_record,
                    base_offset_bits +
                        ctx.toBits(layout.getBaseClassOffset(base_record)),
                    span);
            }
        }

        class CoverageConsumer : public ASTConsumer
        {
        public:
            void HandleTranslationUnit(ASTContext &ctx) override
            {
                if(ctx.getDiagnostics().hasErrorOccurred())
                    return;
                const auto *cl = find_decl<NamespaceDecl>(
                    *ctx.getTranslationUnitDecl(), "cl");
                const auto *detail =
                    cl ? find_decl<NamespaceDecl>(
                             *cl, "native_layout_descriptor_detail")
                       : nullptr;
                const auto *traits = detail ? find_decl<ClassTemplateDecl>(
                                                  *detail, "NativeLayoutTraits")
                                            : nullptr;
                if(!traits || traits->spec_begin() == traits->spec_end())
                {
                    auto &diag = ctx.getDiagnostics();
                    diag.Report(
                        diag.getCustomDiagID(DiagnosticsEngine::Error,
                                             "scanner coverage requires native "
                                             "layout registry definitions"));
                    return;
                }
                unsigned checked = 0;
                unsigned registered = 0;
                for(const auto *entry: traits->specializations())
                {
                    ++registered;
                    if(check_layout(*entry))
                        ++checked;
                }
                llvm::outs()
                    << "Checked " << checked << " of " << registered
                    << " registered native layouts for scanner coverage\n";
            }

        private:
            static bool
            check_layout(const ClassTemplateSpecializationDecl &entry)
            {
                const auto *descriptor =
                    find_decl<VarDecl>(entry, "descriptor");
                const auto *type =
                    find_decl<TypeAliasDecl>(entry, "object_type");
                const auto *value =
                    descriptor ? descriptor->evaluateValue() : nullptr;
                if(!value || !type)
                {
                    auto &diag = entry.getASTContext().getDiagnostics();
                    diag.Report(
                        entry.getLocation(),
                        diag.getCustomDiagID(
                            DiagnosticsEngine::Error,
                            "cannot read registered native layout descriptor"));
                    return false;
                }
                auto descriptor_type = descriptor->getType();
                const auto &references =
                    field_value(*value, descriptor_type, "references");
                const auto references_type =
                    find_decl<FieldDecl>(*descriptor_type->getAsRecordDecl(),
                                         "references")
                        ->getType();
                const auto *kind = find_decl<FieldDecl>(
                    *references_type->getAsRecordDecl(), "kind");
                const auto *static_span = find_decl<EnumConstantDecl>(
                    *kind->getType()->getAsEnumDecl(), "StaticSpan");
                if(field_value(references, references_type, "kind").getInt() !=
                       static_span->getInitVal() ||
                   field_value(references, references_type,
                               "has_custom_strong_slots")
                       .getInt()
                       .getBoolValue() ||
                   !field_value(references, references_type, "visit_weak_units")
                        .isNullPointer())
                    return false;

                const StaticSpan span{field_value(references, references_type,
                                                  "value_offset_words")
                                          .getInt()
                                          .getZExtValue(),
                                      field_value(references, references_type,
                                                  "static_reference_count")
                                          .getInt()
                                          .getZExtValue()};
                const auto &object = *type->getUnderlyingType()
                                          ->getAsCXXRecordDecl()
                                          ->getDefinition();
                check_fields(object, object, 0, span);
                // A virtual base has one offset in the complete object,
                // regardless of the path used to reach it.
                auto &ctx = object.getASTContext();
                const auto &layout = ctx.getASTRecordLayout(&object);
                for(const auto &base: object.vbases())
                {
                    const auto *record =
                        base.getType()->getAsCXXRecordDecl()->getDefinition();
                    check_fields(object, *record,
                                 ctx.toBits(layout.getVBaseClassOffset(record)),
                                 span);
                }
                return true;
            }
        };

        struct CoverageFactory
        {
            std::unique_ptr<ASTConsumer> newASTConsumer()
            {
                return std::make_unique<CoverageConsumer>();
            }
        };
    }  // namespace

    int check_scanner_coverage(clang::tooling::ClangTool &tool)
    {
        CoverageFactory factory;
        return tool.run(
            clang::tooling::newFrontendActionFactory(&factory).get());
    }
}  // namespace cloverlint
