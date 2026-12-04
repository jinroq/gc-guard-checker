# frozen_string_literal: true

require "test/unit"
require "open3"
require "tmpdir"
require "fileutils"

# Compiles the C files in fixtures to LLVM IR with clang -O2, runs the
# gc-guard-check pass on them and checks the reported functions.
class TestGCGuardCheck < Test::Unit::TestCase
  ROOT = File.expand_path("..", __dir__)
  FIXTURES = File.join(__dir__, "fixtures")
  # Paths from the environment are made absolute, as some tests run commands
  # in another directory
  LLVM_BIN = File.expand_path(ENV.fetch("LLVM_BIN", "/usr/lib/llvm-21/bin"))
  RUBY_SRC = File.expand_path(ENV.fetch("RUBY_SRC", "~/dev/ruby/ruby"))
  RUBY_BUILD = File.expand_path(ENV.fetch("RUBY_BUILD", File.join(RUBY_SRC, "build")))
  PLUGIN = File.expand_path(ENV.fetch("GC_GUARD_CHECK_PLUGIN", File.join(ROOT, "build", "GCGuardCheck.so")))
  # A library preloaded into opt only, as the runtime of AddressSanitizer for
  # a plugin built with it (none when empty)
  PRELOAD = ENV["GC_GUARD_CHECK_PRELOAD"]&.then { |path| File.expand_path(path) unless path.empty? }

  # Format of a report: "gc-guard-check: <function>: ..."
  REPORT_RE = /\Agc-guard-check: (\S+):/

  def test_no_report_without_derived_pointer
    assert_equal([], reported_functions("no_derived_pointer.c"))
  end

  def test_report_pointer_used_after_gc_call
    assert_equal(["bad_ptr_used_after_gc"], reported_functions("ptr_used_after_gc.c"))
  end

  def test_no_report_when_guarded_after_last_pointer_use
    assert_equal([], reported_functions("guard_after_use.c"))
  end

  def test_no_report_without_gc_call_between
    assert_equal([], reported_functions("no_gc_call_between.c"))
  end

  def test_guard_before_gc_call_keeps_value_while_slot_is_alive
    assert_equal(["bad_guarded_var_out_of_scope"], reported_functions("guard_before_gc.c"))
  end

  def test_no_report_when_value_is_used_after_pointer
    assert_equal([], reported_functions("value_used_after.c"))
  end

  def test_no_report_when_last_pointer_use_is_before_gc_call
    assert_equal([], reported_functions("ptr_last_use_before_gc.c"))
  end

  def test_report_when_gc_call_is_only_in_one_branch
    assert_equal(["bad_gc_in_one_branch"], reported_functions("gc_in_one_branch.c"))
  end

  def test_loop_reports_only_pointer_taken_outside_loop
    assert_equal(["bad_ptr_outside_loop"], reported_functions("gc_in_loop.c"))
  end

  def test_use_in_next_iteration_is_of_new_value
    assert_equal(["bad_callee_of_temporary_in_loop", "bad_ptr_carried_to_next_iteration",
                  "bad_value_defined_in_loop"],
                 reported_functions("value_defined_in_loop.c"))
  end

  def test_no_report_when_call_between_cannot_trigger_gc
    assert_equal([], reported_functions("non_gc_call_between.c"))
  end

  def test_report_when_unknown_function_is_called_between
    assert_equal(["bad_unknown_call_between"], reported_functions("unknown_call_between.c"))
  end

  def test_report_only_unguarded_value
    reports = analyze("multiple_values.c").lines.grep(REPORT_RE)
    assert_equal(1, reports.size, reports.join)
    assert_match(/derived from %1 /, reports.first)
  end

  def test_report_only_ruby_objects_not_c_pointers_in_value
    assert_equal(["bad_typed_data_used_after_gc"], reported_functions("c_pointer_in_value.c"))
  end

  def test_values_accessed_only_as_scalars_are_c_pointers
    assert_equal(["bad_scalar_and_ruby_object_struct"], reported_functions("tbaa_scalar_access.c"))
  end

  def test_report_includes_source_locations
    report = analyze("ptr_used_after_gc.c").lines.grep(REPORT_RE).first
    assert_match(/ used at \S*ptr_used_after_gc\.c:9 after call to rb_ary_new at \S*ptr_used_after_gc\.c:8 /, report)
  end

  def test_no_report_for_known_non_gc_functions
    assert_equal(%w[bad_pointer_passed_to_rb_raise bad_reallocating bad_similar_name_to_non_gc_function],
                 reported_functions("known_non_gc_functions.c"))
  end

  def test_no_report_when_value_is_live_through_phi
    assert_equal([], reported_functions("value_merged_by_phi.c"))
  end

  def test_guard_on_address_taken_variable
    assert_equal(["bad_slot_overwritten_before_gc"],
                 reported_functions("guard_on_address_taken_var.c"))
  end

  def test_value_known_equal_to_guarded_value
    assert_equal(["bad_guard_on_unequal_value"], reported_functions("guarded_equal_value.c"))
  end

  def test_report_includes_origin_of_value
    origins = analyze("value_origins.c").lines.grep(REPORT_RE).to_h do |l|
      [l[REPORT_RE, 1], l[/ \[origin=(\w+)\]$/, 1]]
    end
    assert_equal({
      "bad_origin_call" => "call",
      "bad_origin_argument" => "argument",
      "bad_origin_loaded" => "loaded",
      "bad_origin_phi_with_call" => "call",
    }, origins)
  end

  def test_io_helpers_that_gc_only_when_raising
    reports = analyze("io_pointer.c").lines.grep(REPORT_RE)
    assert_equal(["bad_origin_through_returned_argument"], reports.map { |l| l[REPORT_RE, 1] })
    assert_match(/\[origin=argument\]$/, reports.first)
  end

  def test_libc_calls_do_not_trigger_gc_unless_given_callback
    assert_equal(%w[bad_libc_call_with_callback bad_libc_call_with_callback_variable],
                 reported_functions("libc_calls.c"))
  end

  def test_library_calls_unknown_to_llvm
    assert_equal(["bad_zlib_deflate"], reported_functions("library_calls_unknown_to_llvm.c"))
  end

  def test_guard_assignment_keeps_value_on_stack
    assert_equal(["bad_guard_assignment_overwritten"], reported_functions("guard_assignment.c"))
  end

  def test_reachability_in_large_function
    assert_equal([], reported_functions("large_function.c"))
  end

  def test_pointer_passed_to_call
    assert_equal(["bad_ptr_passed_to_allocating_call", "bad_ptr_passed_to_memcpy_after_gc"],
                 reported_functions("ptr_passed_to_call.c"))
  end

  def test_value_loaded_from_escaped_slot
    assert_equal(["bad_loaded_then_slot_overwritten"],
                 reported_functions("loaded_from_escaped_slot.c"))
  end

  def test_value_loaded_from_struct_on_stack
    assert_equal(%w[bad_field_overwritten bad_other_field_written bad_struct_given_to_call
                    bad_struct_lifetime_ended],
                 reported_functions("loaded_from_struct_on_stack.c"))
  end

  def test_slots_and_pointers_on_the_same_path
    assert_equal(["bad_call_receiving_last_byte_of_value", "bad_guard_of_copy_on_one_path",
                  "bad_interior_pointer_in_escaped_slot",
                  "bad_origin_argument", "bad_origin_chain_over_limit",
                  "bad_origin_slot_overwritten_before_value", "bad_pointer_kept_after_slot_overwritten",
                  "bad_slot_address_to_scan_args", "bad_slot_overwritten_by_call", "bad_slot_overwritten_through_select"],
                 reported_functions("path_sensitive_slots.c"))
  end

  def test_value_constant_expression
    assert_equal(["bad_constant_expression_value"], reported_functions("constant_value.ll"))
  end

  def test_constant_given_to_function_returning_first_argument
    assert_equal(["bad_taint_check_of_constant"], reported_functions("returned_first_argument_constant.c"))
  end

  def test_gc_call_before_value_defined
    assert_equal([], reported_functions("call_before_value.ll"))
  end

  def test_value_loaded_from_slot_passed_to_call
    assert_equal([], reported_functions("value_loaded_from_slot_to_call.ll"))
  end

  def test_report_not_confirmed_on_one_path_is_marked
    reports = analyze("path_confirmation_edges.c").lines.grep(REPORT_RE)
    refute_empty(reports)
    unconfirmed = reports.select { |l| l.include?("[unconfirmed]") }.map { |l| l[REPORT_RE, 1] }
    assert_equal(["bad_kept_over_tracking_limit"], unconfirmed.uniq)
    assert(reports.all? { |l| l =~ / (\[unconfirmed\] )?\[origin=[a-z]+\]$/ })
  end

  def test_addresses_of_slots
    assert_equal(["bad_address_computed_before_value", "bad_ambiguous_holder", "bad_gep_back_to_slot",
                  "bad_holder_set_by_call", "bad_holder_to_call_reading_it", "bad_slot_address_as_integer",
                  "bad_slot_address_as_integer_in_variable", "bad_slot_address_in_struct_field",
                  "bad_slot_to_other_argument_of_function_reading_values",
                  "bad_store_through_phi_pointing_to_slot", "bad_store_through_returned_address",
                  "bad_store_through_select", "bad_value_stored_through_ambiguous_holder",
                  "bad_value_stored_through_select", "bad_load_through_long_chain_to_slot",
                  "bad_load_through_phi_of_arguments_in_loop", "bad_load_through_phi_of_slots",
                  "bad_load_through_phi_of_slots_in_loop", "bad_load_through_select_in_argument", "bad_load_through_select_of_slots",
                  "bad_load_through_select_of_slots_of_argument"].sort,
                 reported_functions("slot_addresses.ll"))
    # A value read through an address that may be of a slot may be what is
    # stored there
    fresh = reported_functions("slot_addresses.ll", "-gc-guard-check-fresh-only")
    assert_equal(["bad_load_through_long_chain_to_slot", "bad_load_through_phi_of_slots",
                  "bad_load_through_phi_of_slots_in_loop", "bad_load_through_select_of_slots"],
                 fresh.grep(/\Abad_load_through_/))
  end

  def test_holders_of_slot_addresses
    assert_equal(["bad_holder_chosen_by_select", "bad_holder_offset_found_late",
                  "bad_holder_offset_found_late_reversed", "bad_holder_to_asm_output", "bad_holders_at_limit",
                  "bad_holders_over_limit", "bad_holders_with_unused_deeper", "bad_holders_with_used_deeper",
                  "bad_slot_to_asm_output", "bad_struct_same_field"],
                 reported_functions("holder_edges.ll"))
    unconfirmed = analyze("holder_edges.ll").lines.grep(/\[unconfirmed\]/).map { |l| l[REPORT_RE, 1] }
    refute_includes(unconfirmed, "bad_holders_with_unused_deeper")
    refute_includes(unconfirmed, "bad_holders_at_limit")
  end

  def test_writes_to_slots_and_uses_not_followed
    assert_equal(["bad_address_stored_through_holder_pointer", "bad_asm_output_slot_and_input_other",
                  "bad_memcpy_in_holder", "bad_slot_address_integer_in_aggregate",
                  "bad_slot_address_stored_to_argument",
                  "bad_slot_address_through_cmpxchg", "bad_slot_overwritten_by_asm_then_guarded",
                  "bad_slot_overwritten_by_call_then_guarded", "bad_slot_to_asm_with_memory_clobber",
                  "bad_slot_written_by_gc_call_in_loop", "bad_volatile_slot_address_to_global",
                  "bad_integer_round_trip_to_value", "bad_integer_address_advanced_in_loop_to_store",
                  "bad_store_through_frozen_address", "bad_slot_overwritten_by_external_call",
                  "bad_integer_arithmetic_9", "bad_holder_copied_to_global",
                  "bad_merged_offsets_through_frozen_integer",
                  "bad_merged_offsets_through_frozen_integer_2",
                  "bad_stored_through_guarded_ptr_val", "bad_stored_through_guarded_ptr",
                  "bad_integer_reached_by_long_and_short_paths_to_store",
                  "bad_phi_with_constant_stored_then_guarded",
                  "bad_value_stored_on_one_path_then_guarded",
                  "bad_phi_of_value_stored_on_one_path_in_loop"].sort,
                 reported_functions("slot_writes.ll"))
    # Found by the checks before the confirmation on one path, which does not
    # take such a slot either, rather than giving up
    unconfirmed = analyze("slot_writes.ll").lines.grep(/\[unconfirmed\]/).map { |l| l[REPORT_RE, 1] }
    refute_includes(unconfirmed, "bad_volatile_slot_address_to_global")
  end

  def test_fresh_values_only
    all = reported_functions("fresh_values.c")
    assert_equal(%w[bad_callee_of_new_value bad_converted_value bad_external_callee_of_new_value
                    bad_method_result ok_array_element ok_callee_of_array_elements
                    ok_external_callee_of_kept_new_value ok_external_callee_without_callers
                    ok_instance_variable ok_loaded_from_struct],
                 all)
    assert_equal(%w[bad_callee_of_new_value bad_converted_value bad_external_callee_of_new_value
                    bad_method_result],
                 reported_functions("fresh_values.c", "-gc-guard-check-fresh-only"))
  end

  def test_fresh_sources_through_slots_and_functions
    all = %w[bad_first_of_converted_local bad_first_of_local_new_value bad_first_of_second_element
             bad_first_of_variable_element bad_load_of_local_array_element
             bad_load_of_local_array_first bad_nth_of_local_array
             bad_partly_overwritten_local bad_reached_by_two_paths
             bad_reached_by_two_paths_2 bad_scan_args_format_unknown bad_scan_args_from_local_array
             bad_scan_args_rest bad_second_of_local_array bad_slot_address_to_global_in_block
             bad_string_value_in_block bad_weak_identity_of_existing ok_first_of_argv
             ok_first_of_local_array ok_identity_of_existing ok_scan_args_from_held_array
             ok_scan_args_kw_numbers ok_scan_args_numbers ok_slot_only_stored_in_block
             ok_wholly_overwritten_local]
    assert_equal(all, reported_functions("fresh_sources.c"))
    assert_equal(all.grep(/\Abad_/),
                 reported_functions("fresh_sources.c", "-gc-guard-check-fresh-only"))
  end

  # The callers of a function are checked while the callers of theirs are
  # looked up and added to the tables of the analysis
  def test_argument_kept_by_long_chain_of_callers
    assert_equal(["bad_callee_of_long_chain"], reported_functions("argument_chain.c"))
  end

  def test_fresh_argument_report_names_the_caller
    reports = analyze("fresh_values.c", "-gc-guard-check-fresh-only").lines.grep(REPORT_RE)
    line = reports.find { |l| l.start_with?("gc-guard-check: bad_callee_of_new_value:") }
    refute_nil(line)
    assert_match(/\[passed by caller_of_new_value at [^\]]*fresh_values\.c:\d+\] \[origin=argument\]$/, line)
  end

  def test_fresh_values_returned_by_functions_in_module
    all = %w[bad_field_or_new bad_filled bad_first_or_global_of_local_array
             bad_nested_getters_beyond_limit bad_nth_of_argv_or_local bad_recursive_field
             bad_recursive_given_new bad_self_or_field_of_new_value bad_self_or_field_through_two
             bad_store_new_or_global ok_first_or_global_of_held_array
             ok_first_or_global_of_local_array_first ok_global_or_field
             ok_looked_up ok_looked_up_by_id ok_looked_up_in_block ok_recursive_field
             ok_self_or_field_of_deep_argument
             ok_self_or_field_of_existing ok_self_or_field_through_two]
    assert_equal(all, reported_functions("fresh_returned_values.c"))
    assert_equal(all.grep(/\Abad_/),
                 reported_functions("fresh_returned_values.c", "-gc-guard-check-fresh-only"))
  end

  # The bodies of the GC and of the VM running Ruby code are not followed:
  # what they return is read from their memory, but may be a new object
  def test_fresh_values_made_by_gc_and_vm
    names = ->(reports) { reports.lines.filter_map { |l| l[REPORT_RE, 1] }.uniq.sort }
    assert_equal(%w[bad_impl_new_or_global bad_loop_result_or_global bad_new_or_global
                    bad_result_or_global ok_field_or_global],
                 names.(analyze_linked(%w[fresh_allocated.c gc.c])))
    assert_equal(%w[bad_impl_new_or_global bad_loop_result_or_global bad_new_or_global
                    bad_result_or_global],
                 names.(analyze_linked(%w[fresh_allocated.c gc.c], "-gc-guard-check-fresh-only")))
  end

  # A new object written before the call to where the GC finds it (a global
  # variable, memory the caller gives, an object not new) is kept by that
  def test_fresh_values_written_to_where_gc_finds_them
    bad = %w[bad_set_as_ivar_of_given bad_set_as_ivar_of_new_object bad_stored_in_global_on_one_path
             bad_stored_in_malloced bad_stored_into_with_write_barrier
             bad_stored_to_stack_or_object_with_write_barrier bad_stored_to_stack_with_write_barrier
             bad_write_barrier_before_store_on_one_path bad_write_barrier_only
             bad_written_to_field_of_new_object]
    ok = %w[ok_given_and_stored_in_global ok_made_and_stored_in_global_on_one_path ok_pushed
            ok_put_as_key ok_put_as_value ok_registered ok_registered_as_global_object
            ok_set_as_constant ok_set_as_iv ok_set_as_ivar ok_stored_atomically_in_global
            ok_stored_in_array ok_stored_in_global ok_stored_through_argument ok_written_to_field]
    assert_equal((bad + ok).sort, reported_functions("fresh_published.c"))
    assert_equal(bad, reported_functions("fresh_published.c", "-gc-guard-check-fresh-only"))
  end

  # The same before a function returns it, or before it is merged with a
  # value not new, on the path it comes from
  def test_twin_phis_keep_the_value
    assert_equal(%w[bad_phi_in_other_block bad_twin_constant_where_object bad_twin_differing_where_object],
                 reported_functions("twin_phis.ll"))
  end

  def test_fresh_values_written_by_callees
    bad = %w[bad_written_by_callee_on_one_path bad_written_by_recursive_callee bad_written_into_new_list_by_callee
             bad_written_through_argument_by_callee]
    ok = %w[ok_written_by_callee_of_callee ok_written_into_list_by_callee
            ok_written_to_global_by_callee]
    assert_equal((bad + ok).sort, reported_functions("fresh_written_by_callee.c"))
    assert_equal(bad, reported_functions("fresh_written_by_callee.c", "-gc-guard-check-fresh-only"))
    assert_equal(%w[bad_written_before_one_return ok_written_before_both_returns],
                 reported_functions("fresh_written_by_callee_returns.ll"))
    assert_equal(%w[bad_written_before_one_return],
                 reported_functions("fresh_written_by_callee_returns.ll", "-gc-guard-check-fresh-only"))
  end

  def test_fresh_values_written_before_returned_or_merged
    bad = %w[bad_returned_registered_on_one_path bad_returned_registered_or_new
             bad_returned_set_as_ivar_of_new_object bad_set_as_ivar_of_previous_in_loop]
    ok = %w[ok_registered_before_merged ok_returned_cached_or_new_registered
            ok_returned_registered ok_returned_stored_in_global]
    assert_equal((bad + ok).sort, reported_functions("fresh_returned_written.c"))
    assert_equal(bad, reported_functions("fresh_returned_written.c", "-gc-guard-check-fresh-only"))
  end

  def test_fresh_values_with_callers_in_other_files
    assert_equal([], reported_functions("fresh_linked_callee.c", "-gc-guard-check-fresh-only"))
    reports = analyze_linked(%w[fresh_linked_callee.c fresh_linked_caller.c],
                             "-gc-guard-check-fresh-only").lines.grep(REPORT_RE)
    assert_equal(["bad_callee_in_other_file"], reports.map { |l| l[REPORT_RE, 1] }.uniq)
    assert_match(/\[passed by caller_in_other_file at [^\]]*fresh_linked_caller\.c:\d+\]/, reports.first)
  end

  def test_gc_effects_of_functions_in_module
    assert_equal(%w[bad_allocate bad_call_hook bad_call_unknown bad_call_unknown_indirectly
                    bad_catch_raise bad_catch_raise_libc bad_count_weak bad_gc_impl_start bad_ping_unknown
                    bad_setjmp_in_reporting_function bad_sort],
                 reported_functions("gc_effects.c"))
  end

  def test_gmp_functions_do_not_trigger_gc
    assert_equal(%w[bad_gmp_formatted_output bad_no_leading_underscores bad_no_underscore_after_prefix],
                 reported_functions("gmp_calls.c"))
  end

  def test_openssl_functions_without_callbacks_do_not_trigger_gc
    assert_equal(%w[bad_bn_check_prime bad_bn_generate_prime bad_bn_is_prime bad_get0_given_to_allocating
                    bad_no_openssl_prefix
                    bad_no_underscore_after_prefix bad_openssl_named_with_body bad_pem_read
                    bad_pkey_keygen bad_ssl_connect bad_verify_cert],
                 reported_functions("openssl_calls.c"))
  end

  def test_fields_accessed_at_constant_offsets_from_the_object
    assert_equal(%w[bad_field_address_passed bad_through_pointer_selected bad_variable_element_read],
                 reported_functions("field_access.c"))
    assert_equal(%w[bad_either_field bad_either_field_selected],
                 reported_functions("field_access_phis.ll"))
  end

  def test_calls_through_encoding_functions
    assert_equal(%w[bad_apply_all_case_fold bad_other_struct],
                 reported_functions("encoding_function_calls.c"))
  end

  def test_gc_effects_of_functions_in_other_linked_files
    reports = analyze_linked(%w[gc_effects_linked.c gc_effects_other.c gc.c gc/default.c])
    assert_equal(%w[bad_gc_c bad_gc_default bad_other_allocate],
                 reports.lines.filter_map { |l| l[REPORT_RE, 1] }.uniq.sort)
  end

  # Only gc.c and the files under gc/ next to it are the GC's, not every file
  # with a directory named gc somewhere up its path
  def test_gc_files_under_directory_named_gc
    files = %w[gc_effects_linked.c gc_effects_other.c gc.c gc/default.c]
    Dir.mktmpdir do |dir|
      src = File.join(dir, "gc", "src")
      files.each do |f|
        FileUtils.mkdir_p(File.dirname(File.join(src, f)))
        FileUtils.cp(File.join(FIXTURES, f), File.join(src, f))
      end
      FileUtils.cp(File.join(FIXTURES, "gc_effects.c"), src)
      reports = analyze_linked(files, src: src)
      assert_equal(%w[bad_gc_c bad_gc_default bad_other_allocate],
                   reports.lines.filter_map { |l| l[REPORT_RE, 1] }.uniq.sort)
      reports = analyze_linked(%w[gc_effects.c], src: src)
      assert_equal(reported_functions("gc_effects.c"),
                   reports.lines.filter_map { |l| l[REPORT_RE, 1] }.uniq.sort)
    end
  end

  # gc.c compiled with a relative path and -fdebug-compilation-dir=., linked
  # with files of absolute paths: the relative path is taken from the working
  # directory of opt
  def test_gc_files_with_relative_debug_paths
    Dir.mktmpdir do |dir|
      lls = %w[gc_effects_linked.c gc_effects_other.c gc/default.c].map.with_index do |f, i|
        ll = File.join(dir, "#{i}.ll")
        run!(File.join(LLVM_BIN, "clang"), "-O2", "-g", "-S", "-emit-llvm", "-Wno-macro-redefined",
             "-I#{RUBY_SRC}/include", "-I#{arch_include}", File.join(FIXTURES, f), "-o", ll)
        ll
      end
      gc_ll = File.join(dir, "gc.ll")
      run!(File.join(LLVM_BIN, "clang"), "-O2", "-g", "-S", "-emit-llvm", "-fdebug-compilation-dir=.",
           "gc.c", "-o", gc_ll, chdir: FIXTURES)
      linked = File.join(dir, "linked.ll")
      run!(File.join(LLVM_BIN, "llvm-link"), "-S", *lls, gc_ll, "-o", linked)
      reports = run_pass(linked, chdir: FIXTURES)
      assert_equal(%w[bad_gc_c bad_gc_default bad_other_allocate],
                   reports.lines.filter_map { |l| l[REPORT_RE, 1] }.uniq.sort)
    end
  end

  # A file under gc/ without gc.c next to it in the module is not the GC's:
  # the roots of the sources are found from gc.c
  def test_gc_files_need_gc_c_in_module
    reports = analyze_linked(%w[gc_effects_linked.c gc_effects_other.c gc/default.c])
    assert_equal(%w[bad_gc_c bad_other_allocate],
                 reports.lines.filter_map { |l| l[REPORT_RE, 1] }.uniq.sort)
  end

  def test_path_confirmation_edges
    assert_equal(["bad_kept_over_tracking_limit", "bad_slot_lifetime_ended", "bad_value_defined_by_phi"],
                 reported_functions("path_confirmation_edges.c"))
  end

  def test_value_known_to_be_constant_at_gc_call
    assert_equal(["bad_value_not_constant_at_gc"], reported_functions("value_constant_at_gc.c"))
  end

  def test_slot_address_escaping_through_phi
    assert_equal(["bad_slot_address_not_escaping"], reported_functions("slot_address_through_phi.c"))
  end

  def test_value_in_slot_with_volatile_stores
    assert_equal(["bad_volatile_slot_overwritten"], reported_functions("string_value.c"))
  end

  def test_many_copies_of_slot
    assert_equal([], reported_functions("many_slot_copies.c"))
  end

  def test_phis_in_loops
    assert_equal(["bad_gc_call_again_with_pointer", "bad_origin_computed_again_before_call",
                  "bad_origin_phi_computed_again_before_call", "bad_phi_of_new_value",
                  "bad_value_made_from_origin_after_call"],
                 reported_functions("loop_phis.ll"))
  end

  def test_value_stored_to_slot_only_on_some_paths
    assert_equal(["bad_conditionally_stored_to_slot", "bad_copied_before_stored"],
                 reported_functions("conditional_store_to_slot.c"))
  end

  def test_phi_with_constant_incoming_value
    assert_equal(["bad_phi_with_constant_incoming"], reported_functions("phi_with_constant.c"))
  end

  # A value returned by a function reading it through argv of a method is
  # kept by the VM, unless the definition is weak and may be replaced. A
  # function returning different elements of argv by the path is the same.
  # Given a local array instead, any of the elements may be returned.
  def test_value_returned_through_argv_by_weak_function
    expected = ["bad_value_from_first_or_second_of_local_array",
                "bad_value_from_first_or_third_argument", "bad_value_from_weak_first"]
    assert_equal(expected, reported_functions("weak_returned_value.ll"))
    assert_equal(expected, reported_functions("weak_returned_value.ll", "-gc-guard-check-fresh-only"))
  end

  def test_argument_kept_alive_by_callers
    assert_equal(["bad_callback", "bad_callee_of_mixed_callers", "bad_callee_of_temporary",
                  "bad_external_callee", "bad_method_args_array",
                  "bad_method_argv_as_output_of_rb_scan_args", "bad_method_argv_passed_to_writer",
                  "bad_method_argv_stored", "bad_method_called_with_temporary",
                  "bad_method_value_returned_from_weak",
                  "bad_method_with_unknown_argc", "bad_method_writing_argv",
                  "bad_second_argument_not_kept", "bad_value_returned_from_new_array",
                  "bad_variadic_method_called_directly"],
                 reported_functions("argument_kept_by_callers.c"))
  end

  private

  def reported_functions(fixture, *pass_args)
    analyze(fixture, *pass_args).lines.filter_map { |l| l[REPORT_RE, 1] }.uniq.sort
  end

  # A .c fixture is compiled with clang. A .ll fixture is LLVM IR written for
  # shapes that clang does not reliably produce from C (the order of phis, ...).
  def analyze(fixture, *pass_args)
    path = File.join(FIXTURES, fixture)
    return run_pass(path, *pass_args) if fixture.end_with?(".ll")

    Dir.mktmpdir do |dir|
      ll = File.join(dir, "out.ll")
      run!(File.join(LLVM_BIN, "clang"), "-O2", "-g", "-S", "-emit-llvm", "-Wno-macro-redefined",
           "-I#{RUBY_SRC}/include", "-I#{arch_include}", path, "-o", ll)
      run_pass(ll, *pass_args)
    end
  end

  # Compiles the fixtures (in src, FIXTURES by default) and links them into
  # one module, as for a whole program, before running the pass
  def analyze_linked(fixtures, *pass_args, src: FIXTURES)
    Dir.mktmpdir do |dir|
      lls = fixtures.map.with_index do |fixture, i|
        ll = File.join(dir, "#{i}.ll")
        run!(File.join(LLVM_BIN, "clang"), "-O2", "-g", "-S", "-emit-llvm", "-Wno-macro-redefined",
             "-I#{RUBY_SRC}/include", "-I#{arch_include}", File.join(src, fixture), "-o", ll)
        ll
      end
      linked = File.join(dir, "linked.ll")
      run!(File.join(LLVM_BIN, "llvm-link"), "-S", *lls, "-o", linked)
      run_pass(linked, *pass_args)
    end
  end

  def run_pass(ll, *pass_args, chdir: Dir.pwd)
    env = PRELOAD ? { "LD_PRELOAD" => PRELOAD, "ASAN_OPTIONS" => "detect_leaks=0" } : {}
    run!(env, File.join(LLVM_BIN, "opt"), "-load-pass-plugin=#{PLUGIN}",
         "-passes=gc-guard-check", *pass_args, "-disable-output", ll, chdir: chdir)
  end

  def arch_include
    Dir.glob(File.join(RUBY_BUILD, ".ext", "include", "*-*")).first or
      flunk "arch include dir not found under #{RUBY_BUILD}/.ext/include"
  end

  def run!(*cmd)
    out, err, status = Open3.capture3(*cmd)
    assert_true(status.success?, "command failed: #{cmd.grep(String).join(' ')}\n#{err}")
    out
  end
end
