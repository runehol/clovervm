namespace CloverJIT.AArch64

inductive RegisterClass where
  | gpr | simd
  deriving DecidableEq

inductive AllocationType where
  | gpr32Raw | gpr64Raw | gpr64Tagged | simd64 | simd128
  deriving DecidableEq

def AllocationType.registerClass : AllocationType → RegisterClass
  | .gpr32Raw | .gpr64Raw | .gpr64Tagged => .gpr
  | .simd64 | .simd128 => .simd

def AllocationType.width : AllocationType → Nat
  | .gpr32Raw => 4
  | .gpr64Raw | .gpr64Tagged | .simd64 => 8
  | .simd128 => 16

end CloverJIT.AArch64
