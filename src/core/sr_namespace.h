#ifndef SR_NAMESPACE_H
#define SR_NAMESPACE_H

/*
 * Symbol namespacing for the per-scale core builds.
 *
 * The renderer core is compiled ONCE PER SCALE, each time with SOFTRDP_SCALE as
 * a literal, so each copy is exactly the code a single-scale build produces -
 * the preprocessor removes the other scale before the compiler ever sees it.
 * That is the only way to get both scales into one binary with neither paying
 * for the other; asking the optimiser to reconstruct the constant through a
 * runtime argument works until some function stops being inlined, and then it
 * silently does not.
 *
 * The two copies would collide at link time, so this header renames every
 * symbol the core exports. It is force-included by the build (-include) with
 * SR_SCALE_SUFFIX set per copy, so no source file mentions it.
 *
 * Deliberately NOT applied to the platform thread pool: it has no scale
 * dependency and the pool is process-wide, so both cores must share one.
 *
 * If a new non-static function is added to the core and not listed here, the
 * link fails with a duplicate symbol. That is the intended failure mode - loud,
 * at build time, rather than two cores quietly sharing one function.
 *
 * Regenerate with:
 *   nm -g --defined-only <core objects> | awk '$2=="T"{print $3}' | sort -u
 */

#ifndef SR_SCALE_SUFFIX
#error "SR_SCALE_SUFFIX must be defined when building a core copy"
#endif

#define SR_NS_JOIN(a, b) a##b
#define SR_NS_EVAL(a, b) SR_NS_JOIN(a, b)
#define SR_NS(name) SR_NS_EVAL(name, SR_SCALE_SUFFIX)

#define fragment_apply_alpha_packet SR_NS(fragment_apply_alpha_packet)
#define fragment_finish_packet SR_NS(fragment_finish_packet)
#define fragment_fast_compile SR_NS(fragment_fast_compile)
#define fragment_fast_finish_packet SR_NS(fragment_fast_finish_packet)
#define fragment_finish_opaque16 SR_NS(fragment_finish_opaque16)
#define fragment_finish_opaque32 SR_NS(fragment_finish_opaque32)
#define fragment_finish_passthrough16 SR_NS(fragment_finish_passthrough16)
#define fragment_finish_pixel_over_memory16 SR_NS(fragment_finish_pixel_over_memory16)
#define fragment_finish_fog_shade16 SR_NS(fragment_finish_fog_shade16)
#define fragment_finish_fog_shade_over_memory16 SR_NS(fragment_finish_fog_shade_over_memory16)
#define fragment_finish_fog_shade_over_memory_alpha16 SR_NS(fragment_finish_fog_shade_over_memory_alpha16)
#define fragment_finish_fog_constant_over_memory16 SR_NS(fragment_finish_fog_constant_over_memory16)
#define fragment_profile_reset SR_NS(fragment_profile_reset)
#define fragment_profile_snapshot SR_NS(fragment_profile_snapshot)
#define fragment_profile_record SR_NS(fragment_profile_record)
#define fragment_write_packet SR_NS(fragment_write_packet)
#define framebuffer_fill_rect SR_NS(framebuffer_fill_rect)
#define pipeline_combine_pixel SR_NS(pipeline_combine_pixel)
#define pipeline_compile_cache_invalidate SR_NS(pipeline_compile_cache_invalidate)
#define pipeline_compile_cache_reset SR_NS(pipeline_compile_cache_reset)
#define pipeline_compile_color_rectangle SR_NS(pipeline_compile_color_rectangle)
#define pipeline_compile_framebuffer SR_NS(pipeline_compile_framebuffer)
#define pipeline_compile_rectangle SR_NS(pipeline_compile_rectangle)
#define pipeline_compile_triangle SR_NS(pipeline_compile_triangle)
#define pipeline_compile_triangle_cached SR_NS(pipeline_compile_triangle_cached)
#define rdp_combiner_compile_operation SR_NS(rdp_combiner_compile_operation)
#define pipeline_render_copy_rectangle_span SR_NS(pipeline_render_copy_rectangle_span)
#define pipeline_render_rectangle_span SR_NS(pipeline_render_rectangle_span)
#define pipeline_render_triangle_span SR_NS(pipeline_render_triangle_span)
#define pipeline_resolve_tile_bounds SR_NS(pipeline_resolve_tile_bounds)
#define pipeline_setup_rectangle_span SR_NS(pipeline_setup_rectangle_span)
#define pipeline_setup_triangle_span SR_NS(pipeline_setup_triangle_span)
#define raster_coverage_evaluate SR_NS(raster_coverage_evaluate)
#define raster_decode_triangle SR_NS(raster_decode_triangle)
#define raster_submit_rectangle SR_NS(raster_submit_rectangle)
#define raster_submit_triangle SR_NS(raster_submit_triangle)
#define rdp_blender_decode SR_NS(rdp_blender_decode)
#define rdp_blender_evaluate SR_NS(rdp_blender_evaluate)
#define rdp_blender_evaluate_coverage SR_NS(rdp_blender_evaluate_coverage)
#define rdp_combiner_decode SR_NS(rdp_combiner_decode)
#define rdp_combiner_evaluate SR_NS(rdp_combiner_evaluate)
#define rdp_combiner_evaluate_packet SR_NS(rdp_combiner_evaluate_packet)
#define rdp_combiner_evaluate_packet_generic SR_NS(rdp_combiner_evaluate_packet_generic)
#define rdp_combiner_make_passthrough SR_NS(rdp_combiner_make_passthrough)
#define sampler_fast_compile SR_NS(sampler_fast_compile)
#define sampler_fast_can_sample_compact_packet SR_NS(sampler_fast_can_sample_compact_packet)
#define sampler_fast_sample_rgba16_packet SR_NS(sampler_fast_sample_rgba16_packet)
#define sampler_fast_sample_ci4_tlut_point_packet SR_NS(sampler_fast_sample_ci4_tlut_point_packet)
#define sampler_fast_sample_compact_packet SR_NS(sampler_fast_sample_compact_packet)
#define sampler_fast_sample_lod_compact_packet SR_NS(sampler_fast_sample_lod_compact_packet)
#define rdp_command_is_draw SR_NS(rdp_command_is_draw)
#define rdp_command_name SR_NS(rdp_command_name)
#define rdp_command_word_count SR_NS(rdp_command_word_count)
#define rdp_decode_command SR_NS(rdp_decode_command)
#define rdp_execute_command SR_NS(rdp_execute_command)
#define sr_create SR_NS(sr_create)
#define sr_debug_read_sample SR_NS(sr_debug_read_sample)
#define sr_destroy SR_NS(sr_destroy)
#define sr_flush SR_NS(sr_flush)
#define sr_get_debug_stats SR_NS(sr_get_debug_stats)
#define sr_get_vi_frame_info SR_NS(sr_get_vi_frame_info)
#define sr_load_state SR_NS(sr_load_state)
#define sr_memory_init SR_NS(sr_memory_init)
#define sr_memory_release SR_NS(sr_memory_release)
#define sr_process_rdp_list SR_NS(sr_process_rdp_list)
#define sr_save_state SR_NS(sr_save_state)
#define sr_set_host SR_NS(sr_set_host)
#define sr_state_snapshot_size SR_NS(sr_state_snapshot_size)
#define sr_update_screen SR_NS(sr_update_screen)
#define tmem_init SR_NS(tmem_init)
#define tmem_load_tile SR_NS(tmem_load_tile)
#define tmem_rgba16_decode_table SR_NS(tmem_rgba16_decode_table)
#define vi_build_scanout_plan SR_NS(vi_build_scanout_plan)
#define vi_execute_scanout SR_NS(vi_execute_scanout)
#define vi_execute_scanout_threaded SR_NS(vi_execute_scanout_threaded)
#define vi_init SR_NS(vi_init)
#define vi_latch_registers SR_NS(vi_latch_registers)

#endif
