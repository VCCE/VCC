//#define USE_LOGGING
////////////////////////////////////////////////////////////////////////////////
//	Copyright 2015 by Joseph Forgione
//	This file is part of VCC (Virtual Color Computer).
//	
//	VCC (Virtual Color Computer) is free software: you can redistribute itand/or
//	modify it under the terms of the GNU General Public License as published by
//	the Free Software Foundation, either version 3 of the License, or (at your
//	option) any later version.
//	
//	VCC (Virtual Color Computer) is distributed in the hope that it will be
//	useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
//	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General
//	Public License for more details.
//	
//	You should have received a copy of the GNU General Public License along with
//	VCC (Virtual Color Computer). If not, see <http://www.gnu.org/licenses/>.
////////////////////////////////////////////////////////////////////////////////

#include <vcc/util/settings.h>
#include <vcc/util/logger.h>
#include <Windows.h>

namespace VCC::Util
{
	settings::settings(path_type path)
		: path_(move(path))
	{
		// if no output/gui then don't write back to ini, nobody
		// changed anything and doing so is bad for make tools.
		readOnly = (wcsstr(GetCommandLineW(), L"-n"));
	}

	// save string value
	bool settings::write(
		std::string_view section,
		std::string_view key,
		std::string_view value) const
	{
		if (readOnly) return true;
		return ::WritePrivateProfileString(
				section.data(),
				key.data(),
				value.data(),
				path_.c_str());
	}

	// save int value
	bool settings::write
		(std::string_view section,
		 std::string_view key,
		 int value) const
	{
		if (readOnly) return true;
		return ::WritePrivateProfileString(
			section.data(),
			key.data(),
			std::to_string(value).c_str(),
			path_.c_str());
	}

	// save bool value
	bool settings::write_bool
		(std::string_view section,
			std::string_view key,
			bool value) const
	{ 
		if (readOnly) return true;
		int ival = value ? 1 : 0;
		return write(section, key, ival);
	}

	// get char * value
	bool settings::read
		(std::string_view section,
			std::string_view key,
			std::string_view default_value,
			char* buffer,
			size_t buffer_size) const
	{
		return ::GetPrivateProfileStringA(
		section.data(),
		key.data(),
		default_value.data(),
		buffer,
		static_cast<DWORD>(buffer_size),
		path_.c_str());
	}

	// get string value
	std::string settings::read
		(std::string_view section,
			std::string_view key,
			std::string_view default_value) const
	{
		char buffer[MAX_PATH] = {};
		read(section, key, default_value, buffer, sizeof(buffer));
		return std::string(buffer);
	}

	// get int value
	int settings::read
		(std::string_view section,
			std::string_view key,
			int default_value) const
	{
		return ::GetPrivateProfileInt(
				section.data(),
				key.data(),
				default_value,
				path_.c_str());
	}
}
