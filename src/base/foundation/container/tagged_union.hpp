// Copyright 2018-2025 Sam Windell
// SPDX-License-Identifier: GPL-3.0-or-later

// This file contains code from "Sane C++"
// https://github.com/Pagghiu/SaneCppLibraries
// Copyright (c) 2022 - present Stefano Cristiano <pagghiu@gmail.com>
// SPDX-License-Identifier: MIT

#pragma once
#include "base/foundation/container/array.hpp"
#include "base/foundation/container/optional.hpp"
#include "base/foundation/universal_defs.hpp"

#include "config.h"

template <typename T, auto tag>
struct TypeAndTag {
    using Type = T;
    static constexpr auto k_tag = tag;
};

template <typename Type, typename TagType>
concept CompatibleTypeAndTag =
    TriviallyCopyable<typename Type::Type> && Same<RemoveConst<decltype(Type::k_tag)>, TagType>;

template <typename Type, typename... Ts>
concept TypeWithinTypeAndTags = IsTypePresentInVariadicArgs<Type, typename Ts::Type...>;

template <typename TagType>
concept TaggedUnionDefaultConstructible = requires(TagType e) {
    { TaggedUnionDefaultValue(e) };
};

template <typename TagType, CompatibleTypeAndTag<TagType>... Ts>
class TaggedUnion {
    static constexpr usize IndexOfTag(TagType wanted_tag) {
        constexpr Array k_tags {Ts::k_tag...};
        for (auto const index : Range(k_tags.size))
            if (k_tags[index] == wanted_tag) return index;
        PanicIfReached();
    }

    template <TagType k_wanted_tag>
    using TypeForTag = typename Ts...[IndexOfTag(k_wanted_tag)] ::Type;

    template <typename Type>
    static constexpr TagType TypeToTag() {
        TagType t;
        (SetTagIfTypesMatch<Type, Ts>(t), ...);
        return t;
    }

    template <typename Type, typename TypeAndTagType>
    static constexpr void SetTagIfTypesMatch(TagType& tag) {
        if constexpr (Same<Type, typename TypeAndTagType::Type>) tag = TypeAndTagType::k_tag;
    }

    template <typename TypeAndTagType>
    static constexpr void AssertTagIsntAssociatedWithData(TagType tag) {
        ASSERT(
            tag != TypeAndTagType::k_tag,
            "this tag has associated data; setting this object should be done using that data rather than a tag on its own");
    }

    static constexpr usize k_data_size = LargestValue(sizeof(typename Ts::Type)...);
    static constexpr usize k_data_align = LargestValue(alignof(typename Ts::Type)...);

    template <TagType k_wanted_tag>
    constexpr void CallWithTypeIfTagMatches(auto&& function) const {
        if (k_wanted_tag == tag) return function(GetFromTag<k_wanted_tag>());
    }

  public:
    TaggedUnion(TaggedUnion const& other) = default;
    TaggedUnion& operator=(TaggedUnion const& other) = default;

    TaggedUnion() requires TaggedUnionDefaultConstructible<TagType>
    {
        Set(TaggedUnionDefaultValue(TagType {}));
    }

    // Set with a type
    // ===========================================================
    template <TypeWithinTypeAndTags<Ts...> Type>
    TaggedUnion(Type v) {
        Set(v);
    }

    template <TypeWithinTypeAndTags<Ts...> Type>
    TaggedUnion& operator=(Type v) {
        Set(v);
        return *this;
    }

    template <TypeWithinTypeAndTags<Ts...> Type>
    void Set(Type v) {
        *(Type*)storage = v;
        tag = TypeToTag<Type>();
    }

    template <TypeWithinTypeAndTags<Ts...> Type>
    Type& ChangeToType() {
        tag = TypeToTag<Type>();
        return *(Type*)storage;
    }

    // Set with a tag
    // ===========================================================
    TaggedUnion(TagType t) { Set(t); }

    TaggedUnion& operator=(TagType t) {
        Set(t);
        return *this;
    }

    void Set(TagType t) {
        if constexpr (RUNTIME_SAFETY_CHECKS_ON) (AssertTagIsntAssociatedWithData<Ts>(t), ...);
        tag = t;
    }

    template <TagType k_wanted_tag>
    TypeForTag<k_wanted_tag>& ChangeTo() {
        tag = k_wanted_tag;
        return GetFromTag<k_wanted_tag>();
    }

    // Utils
    // ===========================================================
    template <TypeWithinTypeAndTags<Ts...> Type>
    bool Is() const {
        return TypeToTag<Type>() == tag;
    }

    bool operator==(TaggedUnion const& other) const {
        if (tag != other.tag) return false;

        Optional<bool> result;
        Visit([&](auto const& v) { result = v == other.Get<RemoveCVReference<decltype(v)>>(); });

        // If the tag has no associated data, we just compare the tags (which we already did)
        if (!result) return true;
        return *result;
    }

    bool operator!=(TaggedUnion const& other) const {
        if (tag != other.tag) return true;

        Optional<bool> result;
        Visit([&](auto const& v) { result = v != other.Get<RemoveCVReference<decltype(v)>>(); });

        // If the tag has no associated data, we just compare the tags (which we already did)
        if (!result) return false;
        return *result;
    }

    bool operator==(TagType t) const {
        if constexpr (RUNTIME_SAFETY_CHECKS_ON) (AssertTagIsntAssociatedWithData<Ts>(t), ...);
        return t == tag;
    }

    // Get from a type
    // ===========================================================
    template <TypeWithinTypeAndTags<Ts...> Type>
    Type* TryGetMut() const {
        if (Is<Type>()) return (Type*)storage;
        return nullptr;
    }

    template <TypeWithinTypeAndTags<Ts...> Type, typename Self>
    CopyConst<Self, Type>* TryGet(this Self&& self) {
        if (TypeToTag<Type>() == self.tag) return (CopyConst<Self, Type>*)(void const*)self.storage;
        return nullptr;
    }

    template <TypeWithinTypeAndTags<Ts...> Type>
    Optional<Type> TryGetOpt() const {
        if (Is<Type>()) return *(Type*)storage;
        return k_nullopt;
    }

    template <TypeWithinTypeAndTags<Ts...> Type, typename Self>
    CopyConst<Self, Type>& Get(this Self&& self) {
        ASSERT(TypeToTag<Type>() == self.tag);
        return *(CopyConst<Self, Type>*)(void const*)self.storage;
    }

    // Get from a tag
    // ===========================================================
    template <TagType k_wanted_tag, typename Self>
    CopyConst<Self, TypeForTag<k_wanted_tag>>* TryGetFromTag(this Self&& self) {
        if (k_wanted_tag == self.tag) return &self.template GetFromTag<k_wanted_tag>();
        return nullptr;
    }

    template <TagType k_wanted_tag, typename Self>
    CopyConst<Self, TypeForTag<k_wanted_tag>>& GetFromTag(this Self&& self) {
        return *(CopyConst<Self, TypeForTag<k_wanted_tag>>*)(void const*)self.storage;
    }

    // ===========================================================
    void Visit(auto&& function) const { (CallWithTypeIfTagMatches<Ts::k_tag>(function), ...); }

    // don't modify these directly, use the methods
    // ===========================================================
    TagType tag;
    alignas(k_data_align) u8 storage[k_data_size];
};
