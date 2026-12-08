import unittest

from race_line_twin_gen import convert_function, translate_statement


class LocalRegisterTests(unittest.TestCase):
    def test_function_keeps_local_condition_and_carry_registers(self):
        source = """DEFINE_REX_FUNC(sub_80000000) {
    REX_FUNC_PROLOGUE();
    PPCCRRegister cr0{};
    PPCXERRegister xer{};
    xer.ca = 1;
    cr0.Compare<i32>(ctx.r3.s32, 0, xer);
    if (cr0.eq) goto loc_80000008;
    ctx.r3.u64 = 7;
loc_80000008:
    return;
}"""
        used = set()
        twin = "\n".join(convert_function("sub_80000000", source, used, []))
        self.assertIn("PPCCRRegister cr0{};", twin)
        self.assertIn("PPCXERRegister xer{};", twin)
        self.assertIn("cr0.Compare<i32>(c.r3.s32, 0, xer);", twin)
        self.assertIn("if (cr0.eq) goto loc_80000008;", twin)
        self.assertEqual(used, {"r3"})

    def test_vector_comparison_uses_the_named_condition_register(self):
        statement = "{}.SetFromMask(simde_mm_load_ps({}.f32), 15);"
        self.assertEqual(translate_statement(statement.format("cr6", "v70")),
                         "CR6_MASK(cr6, v70, 15);")
        self.assertEqual(translate_statement(statement.format("ctx.cr6", "ctx.v2")),
                         "CR6_MASK(c.cr6, c.v2, 15);")

    def test_function_local_nonvolatile_and_sync(self):
        self.assertEqual(translate_statement("PPCVRegister v70{};"), "PPCVRegister v70{};")
        self.assertEqual(translate_statement("f14.f64 = f64(f32(ctx.f1.f64));"),
                         "f14.f64 = S(c.f1.f64);")
        self.assertEqual(translate_statement("ctx.r14 = r14;"), "c.r14 = r14;")
        self.assertEqual(translate_statement("r14 = ctx.r14;"), "r14 = c.r14;")
        self.assertIsNone(translate_statement("r14 = ctx.r15;"))


if __name__ == "__main__":
    unittest.main()
