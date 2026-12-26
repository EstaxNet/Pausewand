// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#pragma once

// The engine's layout (REDengine 4, as RED4ext.SDK describes it): where its classes, functions, properties and systems
// keep what is read of them, and its functions' ids in the game's address file. Header only.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace xm::red4 {

inline constexpr std::uintptr_t kClassParent = 0x10;      // a class: its parent class
inline constexpr int kMostParents = 64;                   // a deeper class chain: not one (a wrong pointer)
inline constexpr std::uintptr_t kClassProps = 0x28;       // its properties (array pointer)
inline constexpr std::uintptr_t kClassPropCount = 0x34;   // and their count (u32)
inline constexpr std::uintptr_t kClassFuncs = 0x48;       // its functions (array pointer)
inline constexpr std::uintptr_t kClassFuncCount = 0x54;   // and their count (u32)
inline constexpr std::uintptr_t kClassSize = 0x68;        // an object's size (u32)
inline constexpr std::uintptr_t kClassStatics = 0x58;     // its static functions (array pointer)
inline constexpr std::uintptr_t kClassStaticCount = 0x64; // and their count (u32)
inline constexpr std::uintptr_t kWeatherSystem = 0x40;    // the weather's script interface: the world's weather system
inline constexpr std::uintptr_t kWeatherCycle = 0x8C;     // the weather system: it cycles its weathers itself (bool)
inline constexpr std::uintptr_t kFuncShortName = 0x10;    // a function object: its short name ("GetPlayer")
inline constexpr std::uintptr_t kFuncReturn = 0x18;       // its return value's property (none: no return)
inline constexpr std::uintptr_t kFuncParams = 0x28;       // its parameters (array of properties)
inline constexpr std::uintptr_t kFuncParamCount = 0x34;   // and their count (u32)
inline constexpr std::uintptr_t kFuncFlags = 0xA8;        // its flags (u32): RED4ext's CBaseFunction::Flags
inline constexpr std::uint32_t kFlagNative = 1 << 0;      // native: run by ExecuteNative, else by ExecuteScripted
inline constexpr std::uint32_t kFlagStatic = 1 << 1;      // static: called without an object
inline constexpr std::uintptr_t kPropName = 0x08;         // a property (CProperty): its name; its type at 0
inline constexpr std::uintptr_t kPropOffset = 0x20;       // where its value is (u32)
inline constexpr std::uintptr_t kPropFlags = 0x28;        // its flags (u32)
inline constexpr std::uint32_t kPropScripted = 0x20;      // a script's property: its value in the instance's value holder
inline constexpr std::uintptr_t kInstanceClass = 0x30;    // an instance (IScriptable): its class
inline constexpr std::uintptr_t kInstanceValues = 0x38;   // and its value holder, its scripted properties' values
inline constexpr std::size_t kObjectGetType = 0x08;      // an engine object (ISerializable): GetType(), its class
inline constexpr std::size_t kTypeGetSize = 0x10;         // a type (rtti::IType): GetSize()
inline constexpr std::size_t kTypeDestruct = 0x40;        // Destruct(void* value)
inline constexpr std::size_t kTypeAssign = 0x50;          // Assign(void* to, const void* from): a copy, references counted
inline constexpr std::size_t kTypeGetKind = 0x20;         // GetType(): its kind (RED4ext's ERTTIType)
inline constexpr std::uint64_t kKindEnum = 5;             // an enum's kind: held in plain bytes, nothing owned
inline constexpr std::uint64_t kKindHandle = 9;           // a handle's kind (a strong one): what "new <Class>" fills
inline constexpr std::uint64_t kKindWeakHandle = 10;    // a weak handle's kind (wref<>)
// The other types held in plain bytes, by name: what set writes.
inline constexpr std::string_view kPlainTypes[] = {"Bool",   "Int8",  "Uint8",  "Int16", "Uint16", "Int32",
                                                   "Uint32", "Int64", "Uint64", "Float", "Double", "CName"};
inline constexpr std::uintptr_t kEnumNames = 0x28;        // an enum (CEnum): its values' names (array pointer)
inline constexpr std::uintptr_t kEnumCount = 0x34;        // their count (u32)
inline constexpr std::uintptr_t kEnumValues = 0x38;       // their values (int64 each)
inline constexpr std::uint32_t kMaxEnumValues = 4096;     // more than this: not an enum
inline constexpr std::size_t kRegistryGetType = 0x00;     // the registry (CRTTISystem): GetType(CName)
inline constexpr std::size_t kRegistryGetClass = 0x10;    // GetClass(CName)
inline constexpr std::size_t kRegistryGlobals = 0x48;     // GetGlobalFunctions(DynArray&)
inline constexpr std::size_t kInstanceGetSystem = 0x08;   // the game instance: GetSystem(type)
inline constexpr std::uintptr_t kEngineFramework = 0x348; // the game engine: its framework
inline constexpr std::uintptr_t kFrameworkInstance = 0x10; // the framework: the game instance
inline constexpr std::uint32_t kMaxParams = 32;           // more parameters than this: no function's (a wrong object)

// The engine's functions' ids in the address file: RED4ext.SDK's AddressHashes.hpp, Codeware's AddressLib for the weather's.
inline constexpr std::uint32_t kIdStackVtable = 0x349A0EE1;     // CStack_vtbl
inline constexpr std::uint32_t kIdExecuteNative = 0xE1321AEB;   // CBaseFunction_ExecuteNative
inline constexpr std::uint32_t kIdExecuteScripted = 0xE1F920D6; // CBaseFunction_ExecuteScripted
inline constexpr std::uint32_t kIdRegistry = 0x4A610F64;        // CRTTISystem_Get
inline constexpr std::uint32_t kIdGameEngine = 0x97F209D6;      // CGameEngine
inline constexpr std::uint32_t kIdStringCtor = 0xC81F0AAB;      // CString_ctor_str
inline constexpr std::uint32_t kIdCreateInstance = 0x5A800F1D; // CClass_CreateInstance
inline constexpr std::uint32_t kIdHandleCtor = 0xBA0C115D;      // Handle_ctor
inline constexpr std::uint32_t kIdWeatherByName = 2334794340;   // RuntimeSystemWeather_SetWeatherByName
inline constexpr std::uint32_t kIdWeatherByIndex = 2987664085;  // RuntimeSystemWeather_SetWeatherByIndex

} // namespace xm::red4
