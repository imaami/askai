/** @file pipeline.h
 *
 * The tool pipeline, a plugin built into askai. A call of pipeline runs
 * calls of the tools of plugins that askai loaded from files, in order.
 * Each call after the first gets the output of the call before as its
 * argument input, which it reads as records (mcp_slot_records()), and the
 * first call gets the argument input of the pipeline, if any. The output
 * of the pipeline is the output of its last call, which the pipeline lends
 * its own call (mcp_slot_lend()). A call that fails ends the pipeline with
 * its text.
 *
 * The calls are nested calls of the call of pipeline
 * (mcp_slot_nested_start()), with the user and the permissions of its
 * caller: a client calls the tools
 * that its role grants, and the turns of an ask call the tools that askai
 * lends them. pipeline checks every call before the first one starts. The
 * option --pipeline offers the tool.
 */
#ifndef ASKAI_SRC_PIPELINE_H_
#define ASKAI_SRC_PIPELINE_H_

struct plugin;

extern struct plugin const pipeline_plugin;

#endif /* ASKAI_SRC_PIPELINE_H_ */
