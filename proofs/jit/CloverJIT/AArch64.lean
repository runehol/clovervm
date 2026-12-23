namespace CloverJIT.AArch64

inductive RegisterClass where
  | gpr | simd
  deriving DecidableEq

inductive AllocationType where
  | gpr32 | gpr64 | taggedGpr64 | simd64 | simd128
  deriving DecidableEq

def AllocationType.registerClass : AllocationType → RegisterClass
  | .gpr32 | .gpr64 | .taggedGpr64 => .gpr
  | .simd64 | .simd128 => .simd

def AllocationType.width : AllocationType → Nat
  | .gpr32 => 4
  | .gpr64 | .taggedGpr64 | .simd64 => 8
  | .simd128 => 16

end CloverJIT.AArch64
