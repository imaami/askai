/** @file pipeline.h
 *
 * The tool pipeline, a plugin built into askai. A call of pipeline runs
 * calls of the tools of plugins that askai loaded from files as the stages
 * of a pipeline (mcp_slot_stages() of src/mcp.h), as a shell pipes
 * commands: the stages run together, and a pipe joins each to the next.
 * The records that a stage writes are the records that the next stage
 * reads, as they are, and the text output of a stage becomes records of
 * its lines when the stage ends. The first stage reads the argument input
 * of the pipeline, if any. The output of the pipeline is the output of its
 * last stage, which the pipeline lends its own call (mcp_slot_lend()). A
 * stage that fails ends the pipeline with its text.
 *
 * The stages run with the user and the permissions of the caller of the
 * pipeline: a client calls the tools that its role grants, and the turns
 * of an ask call the tools that askai lends them. pipeline checks every
 * call before the stages start. The option --pipeline offers the tool.
 */
#ifndef ASKAI_SRC_PIPELINE_H_
#define ASKAI_SRC_PIPELINE_H_

struct plugin;

extern struct plugin const pipeline_plugin;

#endif /* ASKAI_SRC_PIPELINE_H_ */
