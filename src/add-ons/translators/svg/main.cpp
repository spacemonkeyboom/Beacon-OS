/*
 * Copyright 2026, The Beacon Project.
 * Distributed under the terms of the MIT License.
 */


#include "SVGTranslator.h"

#include "TranslatorWindow.h"
#include <Application.h>
#include <Catalog.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "main"


int
main(int /*argc*/, char** /*argv*/)
{
	BApplication app("application/x-vnd.Beacon-SVGTranslator");
	if (LaunchTranslatorWindow(new SVGTranslator,
			B_TRANSLATE("SVG settings")) != B_OK)
		return 1;
	app.Run();
	return 0;
}
